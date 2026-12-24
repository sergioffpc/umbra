// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render delegate creates its prims, chooses what the meshes of a frame
// depend on, and commits. include/umbra/render/frontend/delegate/hydra.h
// explains Hydra, and the sync and the commit of a frame.
//
// 1. Create*. Hydra asks for a prim. The prim gets what it needs to convert its
//    data: the counter, the stage's scale and up axis, the shutter and the
//    dicing view. It holds the shutter and the view by reference, so it sees
//    what is chosen later. The render delegate notes the prim by its path in
//    prims_, and hands it to Hydra. Hydra owns it until Destroy*, where the
//    render delegate forgets it.
// 2. ChooseShutter runs once the cameras have synced, from the render task's
//    Sync. The shutter is that of the settings' camera, unless motion blur is
//    off or the shutter spans no time.
// 3. ChooseDicing. The view is the settings' camera over that shutter. When the
//    view changed, the smooth surfaces need other triangles, so every refined
//    mesh is refined again, in parallel. Hydra cannot do this: while it syncs,
//    it accepts no request to sync a prim again.
// 4. Place. Each light that changed is placed over the shutter. Then Place
//    finds the portals that the placed domes target. From one frame to the
//    next, a portal may become a target, or stop being one. The commit then
//    needs lights that did not change, and whose host copies are gone. Place
//    reads those again.
// 5. CommitResources. On the first frame, it counts every rprim that Hydra did
//    not sync, so that the progress reaches its total. Then the committer runs.
//    The host copies stay, since the change set points into them. The frame in
//    progress that owns the change set has them freed, once every device has
//    committed it.

#include "umbra/render/frontend/delegate/hydra.h"

#include <pxr/base/tf/token.h>
#include <pxr/base/work/loops.h>
#include <pxr/imaging/hd/bprim.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/extComputation.h>
#include <pxr/imaging/hd/instancer.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/renderPass.h>
#include <pxr/imaging/hd/resourceRegistry.h>
#include <pxr/imaging/hd/rprim.h>
#include <pxr/imaging/hd/rprimCollection.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/sprim.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdsi/renderSettingsFilteringSceneIndex.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/quantity/index.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/frontend/delegate/camera_prim.h"
#include "umbra/render/frontend/delegate/instancer.h"
#include "umbra/render/frontend/delegate/light.h"
#include "umbra/render/frontend/delegate/material.h"
#include "umbra/render/frontend/delegate/material_prim.h"
#include "umbra/render/frontend/delegate/mesh_prim.h"
#include "umbra/render/frontend/delegate/motion_samples.h"
#include "umbra/render/frontend/delegate/render_pass.h"
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/delegate/render_settings_prim.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/delegate/unsupported_prim.h"
#include "umbra/render/frontend/scene/host_copy.h"
#include "umbra/render/frontend/subdivision/dicing.h"

namespace umbra::render::frontend::delegate {
namespace {

// A prim for Hydra to own, as a pointer to its Hydra base. Hydra gives it
// back to the matching Destroy method, which deletes it.
template <typename Base, typename Prim>
Base* Release(std::unique_ptr<Prim> prim) {
  return prim.release();
}

// The purpose of prims with no other: "default", which Hydra's render tags
// call "geometry".
const pxr::TfToken& DefaultPurpose() {
  static const pxr::TfToken kDefault("default");
  return kDefault;
}

// Forgets `prim`, about to be destroyed, when `prims` holds it. The pointer
// is compared as well as the path, since a prim of another kind may share
// the path.
template <typename Prim, typename Base>
void Forget(std::map<pxr::SdfPath, Prim*>& prims, const Base& prim) {
  const auto found = prims.find(prim.GetId());
  if (found != prims.end() && found->second == &prim) {
    prims.erase(found);
  }
}

// The rprim types umbra does not take, which are only counted.
const pxr::TfTokenVector& UnsupportedRprimTypes() {
  static const pxr::TfTokenVector kTypes = {
      pxr::HdPrimTypeTokens->basisCurves,
      pxr::HdPrimTypeTokens->points,
      pxr::HdPrimTypeTokens->volume,
  };
  return kTypes;
}

// The placed PortalLights of `lights` that a placed dome light targets. The
// commit gives these to the devices. A portal that no placed dome targets is
// left out.
std::set<pxr::SdfPath> GuidedPortals(
    const std::map<pxr::SdfPath, LightPrim*>& lights) {
  const auto is_placed_portal = [&lights](const pxr::SdfPath& target) {
    const auto portal = lights.find(target);
    return portal != lights.end() && portal->second->IsPortal() &&
           portal->second->IsPlaced();
  };
  std::set<pxr::SdfPath> guided;
  for (const auto& [path, light] : lights) {
    if (light->IsPlaced()) {
      std::ranges::copy_if(light->portals(),
                           std::inserter(guided, guided.end()),
                           is_placed_portal);
    }
  }
  return guided;
}

// Whether the render delegate syncs sprims of `type` as lights.
bool IsLightPrimType(const pxr::TfToken& type) {
  return std::ranges::find(LightPrimTypes(), type) != LightPrimTypes().end();
}

}  // namespace

RenderDelegate::RenderDelegate(
    SyncCounter& counter, const pxr::UsdStage& stage,
    StageConventions conventions, Committer committer,
    std::span<device::pipeline::Device* const> devices)
    : counter_(&counter),
      stage_(&stage),
      meters_per_unit_(conventions.meters_per_unit),
      up_axis_(conventions.up_axis),
      committer_(std::move(committer)),
      devices_(devices),
      registry_(std::make_shared<pxr::HdResourceRegistry>()) {
  // Hydra has no dirty bit for a mesh's emission. Map one before any mesh
  // syncs.
  MapEmissionToDirtyBit();
}

RenderDelegate::~RenderDelegate() = default;

std::size_t RenderDelegate::PrimCount() const {
  return prims_.settings.size() + prims_.cameras.size() +
         prims_.materials.size() + prims_.meshes.size() +
         prims_.instancers.size() + prims_.unsupported.size() +
         prims_.lights.size();
}

scene::Shutter RenderDelegate::ShutterOf(const pxr::SdfPath& settings) const {
  const auto found = prims_.settings.find(settings);
  if (found == prims_.settings.end() ||
      found->second->framing().motion_blur == MotionBlur::kDisabled) {
    return {};
  }
  const auto camera = prims_.cameras.find(found->second->CameraPath());
  if (camera == prims_.cameras.end()) {
    return {};
  }
  const scene::Shutter shutter = camera->second->OwnShutter();
  return IsMotionBlurred(shutter) ? shutter : scene::Shutter{};
}

void RenderDelegate::ChooseShutter(const pxr::SdfPath& settings) {
  prims_.shutter = ShutterOf(settings);
}

subdivision::DicingView RenderDelegate::DicingOf(
    const pxr::SdfPath& settings) const {
  const auto found = prims_.settings.find(settings);
  if (found == prims_.settings.end()) {
    return {};
  }
  const RenderSettingsPrim& prim = *found->second;
  const subdivision::Pixels<double> rate = prim.dicing_rate().rate;
  const auto camera = prims_.cameras.find(prim.CameraPath());
  if (camera == prims_.cameras.end()) {
    return {.scale = {}, .eyes = {}, .rate = rate};
  }
  return subdivision::DicingViewOf(camera->second->Sampled(prims_.shutter),
                                   ImagesOf(prim), rate);
}

void RenderDelegate::ChooseDicing(const pxr::SdfPath& settings) {
  subdivision::DicingView view = DicingOf(settings);
  if (view == prims_.dicing) {
    return;
  }
  prims_.dicing = std::move(view);
  // The meshes hold prims_.dicing by reference, so refining them reads the
  // new view.
  std::vector<MeshPrim*> refined;
  for (const auto& [path, mesh] : prims_.meshes) {
    if (mesh->IsRefined()) {
      refined.push_back(mesh);
    }
  }
  if (refined.empty()) {
    return;
  }
  pxr::WorkParallelForEach(refined.begin(), refined.end(),
                           [](MeshPrim* mesh) { mesh->RefineForView(); });
  UMBRA_LOG_DEBUG(kUsd, "the view changed: {} subdivided mesh{} refined again",
                  base::diagnostic::FormatCount(refined.size()),
                  refined.size() == 1 ? "" : "es");
}

void RenderDelegate::Place(const pxr::TfTokenVector& render_tags) {
  for (const auto& [path, light] : prims_.lights) {
    if (light->IsChanged()) {
      light->Place(prims_.shutter, render_tags);
    }
  }
  GuidePortals(render_tags);
}

void RenderDelegate::GuidePortals(const pxr::TfTokenVector& render_tags) {
  std::set<pxr::SdfPath> guided = GuidedPortals(prims_.lights);
  std::vector<pxr::SdfPath> flipped;
  std::ranges::set_symmetric_difference(guided, prims_.guided_portals,
                                        std::back_inserter(flipped));
  prims_.guided_portals = std::move(guided);
  for (const pxr::SdfPath& portal : flipped) {
    // A portal committed anew needs its host copy. A dome needs the ids of
    // its portals.
    const auto found = prims_.lights.find(portal);
    if (found != prims_.lights.end() &&
        prims_.guided_portals.contains(portal)) {
      found->second->ReadAgain(prims_.shutter, render_tags);
    }
    ReadDomesAgain(portal, render_tags);
  }
}

void RenderDelegate::ReadDomesAgain(const pxr::SdfPath& portal,
                                    const pxr::TfTokenVector& render_tags) {
  for (const auto& [path, light] : prims_.lights) {
    if (light->IsPlaced() && std::ranges::contains(light->portals(), portal)) {
      light->ReadAgain(prims_.shutter, render_tags);
    }
  }
}

pxr::TfTokenVector RenderDelegate::RenderTags(
    const pxr::SdfPath& settings) const {
  const auto found = prims_.settings.find(settings);
  if (found == prims_.settings.end()) {
    return {};
  }
  pxr::TfTokenVector tags;
  for (const pxr::TfToken& purpose : found->second->GetIncludedPurposes()) {
    // Hydra tags the rprims of the default purpose "geometry".
    tags.push_back(purpose == DefaultPurpose()
                       ? pxr::HdRenderTagTokens->geometry
                       : purpose);
  }
  return tags;
}

std::optional<std::expected<Committed, base::core::Error>>
RenderDelegate::TakeCommitted() {
  return std::exchange(committed_, std::nullopt);
}

const pxr::TfTokenVector& RenderDelegate::GetSupportedRprimTypes() const {
  static const pxr::TfTokenVector kTypes = [] {
    pxr::TfTokenVector types = {pxr::HdPrimTypeTokens->mesh};
    const pxr::TfTokenVector& unsupported = UnsupportedRprimTypes();
    types.insert(types.end(), unsupported.begin(), unsupported.end());
    return types;
  }();
  return kTypes;
}

const pxr::TfTokenVector& RenderDelegate::GetSupportedSprimTypes() const {
  static const pxr::TfTokenVector kTypes = [] {
    pxr::TfTokenVector types = {
        pxr::HdPrimTypeTokens->camera,
        pxr::HdPrimTypeTokens->material,
        pxr::HdPrimTypeTokens->extComputation,
    };
    const pxr::TfTokenVector& lights = LightPrimTypes();
    types.insert(types.end(), lights.begin(), lights.end());
    return types;
  }();
  return kTypes;
}

const pxr::TfTokenVector& RenderDelegate::GetSupportedBprimTypes() const {
  static const pxr::TfTokenVector kTypes = {
      pxr::HdPrimTypeTokens->renderSettings,
  };
  return kTypes;
}

pxr::TfToken RenderDelegate::GetMaterialBindingPurpose() const {
  // umbra renders final images. A mesh takes the material for "full", or else
  // the one for all purposes.
  return pxr::HdTokens->full;
}

pxr::TfTokenVector RenderDelegate::GetMaterialRenderContexts() const {
  return MaterialRenderContexts();
}

pxr::TfTokenVector RenderDelegate::GetShaderSourceTypes() const {
  return ShaderSourceTypes();
}

pxr::HdResourceRegistrySharedPtr RenderDelegate::GetResourceRegistry() const {
  return registry_;
}

pxr::HdRenderPassSharedPtr RenderDelegate::CreateRenderPass(
    pxr::HdRenderIndex* index, const pxr::HdRprimCollection& collection) {
  return std::make_shared<RenderPass>(index, collection, devices_, film_carry_);
}

pxr::HdInstancer* RenderDelegate::CreateInstancer(
    pxr::HdSceneDelegate* delegate, const pxr::SdfPath& prim_id) {
  auto instancer = std::make_unique<InstancerPrim>(delegate, prim_id, *counter_,
                                                   prims_.shutter);
  prims_.instancers[prim_id] = instancer.get();
  return Release<pxr::HdInstancer>(std::move(instancer));
}

void RenderDelegate::DestroyInstancer(pxr::HdInstancer* instancer) {
  const std::unique_ptr<pxr::HdInstancer> owned(instancer);
  Forget(prims_.instancers, *instancer);
}

pxr::HdRprim* UMBRA_NULLABLE RenderDelegate::CreateRprim(
    const pxr::TfToken& type_id, const pxr::SdfPath& prim_id) {
  if (type_id == pxr::HdPrimTypeTokens->mesh) {
    auto mesh = std::make_unique<MeshPrim>(prim_id, *counter_, meters_per_unit_,
                                           prims_.shutter, prims_.dicing);
    prims_.meshes[prim_id] = mesh.get();
    return Release<pxr::HdRprim>(std::move(mesh));
  }
  for (const pxr::TfToken& unsupported : UnsupportedRprimTypes()) {
    if (type_id == unsupported) {
      auto prim =
          std::make_unique<UnsupportedPrim>(type_id, prim_id, *counter_);
      prims_.unsupported[prim_id] = prim.get();
      return Release<pxr::HdRprim>(std::move(prim));
    }
  }
  return nullptr;
}

void RenderDelegate::DestroyRprim(pxr::HdRprim* rprim) {
  const std::unique_ptr<pxr::HdRprim> owned(rprim);
  Forget(prims_.meshes, *rprim);
  Forget(prims_.unsupported, *rprim);
}

pxr::HdSprim* UMBRA_NULLABLE RenderDelegate::CreateSprim(
    const pxr::TfToken& type_id, const pxr::SdfPath& prim_id) {
  if (IsLightPrimType(type_id)) {
    auto light = std::make_unique<LightPrim>(type_id, prim_id, counter_,
                                             meters_per_unit_, up_axis_);
    prims_.lights[prim_id] = light.get();
    return Release<pxr::HdSprim>(std::move(light));
  }
  if (type_id == pxr::HdPrimTypeTokens->material) {
    auto material = std::make_unique<MaterialPrim>(prim_id, counter_);
    prims_.materials[prim_id] = material.get();
    return Release<pxr::HdSprim>(std::move(material));
  }
  // An ext computation holds no render data. The meshes whose primvars it
  // computes run it as they sync. It is neither counted nor committed.
  if (type_id == pxr::HdPrimTypeTokens->extComputation) {
    return Release<pxr::HdSprim>(
        std::make_unique<pxr::HdExtComputation>(prim_id));
  }
  if (type_id != pxr::HdPrimTypeTokens->camera) {
    return nullptr;
  }
  auto camera =
      std::make_unique<CameraPrim>(prim_id, counter_, meters_per_unit_);
  prims_.cameras[prim_id] = camera.get();
  return Release<pxr::HdSprim>(std::move(camera));
}

pxr::HdSprim* UMBRA_NULLABLE
RenderDelegate::CreateFallbackSprim(const pxr::TfToken& type_id) {
  if (IsLightPrimType(type_id)) {
    return Release<pxr::HdSprim>(
        std::make_unique<LightPrim>(type_id, pxr::SdfPath::EmptyPath(), nullptr,
                                    meters_per_unit_, up_axis_));
  }
  if (type_id == pxr::HdPrimTypeTokens->material) {
    return Release<pxr::HdSprim>(
        std::make_unique<MaterialPrim>(pxr::SdfPath::EmptyPath(), nullptr));
  }
  if (type_id == pxr::HdPrimTypeTokens->extComputation) {
    return Release<pxr::HdSprim>(
        std::make_unique<pxr::HdExtComputation>(pxr::SdfPath::EmptyPath()));
  }
  if (type_id != pxr::HdPrimTypeTokens->camera) {
    return nullptr;
  }
  return Release<pxr::HdSprim>(std::make_unique<CameraPrim>(
      pxr::SdfPath::EmptyPath(), nullptr, meters_per_unit_));
}

void RenderDelegate::DestroySprim(pxr::HdSprim* sprim) {
  const std::unique_ptr<pxr::HdSprim> owned(sprim);
  Forget(prims_.cameras, *sprim);
  Forget(prims_.materials, *sprim);
  Forget(prims_.lights, *sprim);
}

pxr::HdBprim* UMBRA_NULLABLE RenderDelegate::CreateBprim(
    const pxr::TfToken& type_id, const pxr::SdfPath& prim_id) {
  if (type_id != pxr::HdPrimTypeTokens->renderSettings) {
    return nullptr;
  }
  // hdsi's render settings filter adds a fallback prim of its own, which is
  // not the stage's. It is not counted, and it is never the settings
  // rendered.
  if (prim_id ==
      pxr::HdsiRenderSettingsFilteringSceneIndex::GetFallbackPrimPath()) {
    return Release<pxr::HdBprim>(
        std::make_unique<RenderSettingsPrim>(prim_id, nullptr, nullptr));
  }
  auto settings =
      std::make_unique<RenderSettingsPrim>(prim_id, counter_, stage_);
  prims_.settings[prim_id] = settings.get();
  return Release<pxr::HdBprim>(std::move(settings));
}

pxr::HdBprim* UMBRA_NULLABLE
RenderDelegate::CreateFallbackBprim(const pxr::TfToken& type_id) {
  if (type_id != pxr::HdPrimTypeTokens->renderSettings) {
    return nullptr;
  }
  return Release<pxr::HdBprim>(std::make_unique<RenderSettingsPrim>(
      pxr::SdfPath::EmptyPath(), nullptr, nullptr));
}

void RenderDelegate::DestroyBprim(pxr::HdBprim* bprim) {
  const std::unique_ptr<pxr::HdBprim> owned(bprim);
  Forget(prims_.settings, *bprim);
}

void RenderDelegate::CountNotSynced() {
  for (const auto& [path, mesh] : prims_.meshes) {
    if (mesh->state() == MeshState::kNotSynced) {
      counter_->Add();
    }
  }
  for (const auto& [path, instancer] : prims_.instancers) {
    if (!instancer->IsSynced()) {
      counter_->Add();
    }
  }
  for (const auto& [path, prim] : prims_.unsupported) {
    if (!prim->IsSynced()) {
      counter_->Add();
    }
  }
}

void RenderDelegate::FreeHostCopies() {
  for (const auto& [path, camera] : prims_.cameras) {
    camera->FreeHostCopy();
  }
  for (const auto& [path, material] : prims_.materials) {
    material->FreeHostCopy();
  }
  for (const auto& [path, mesh] : prims_.meshes) {
    mesh->FreeHostCopy();
  }
  for (const auto& [path, light] : prims_.lights) {
    light->FreeHostCopy();
  }
}

void RenderDelegate::CommitResources(pxr::HdChangeTracker* /*tracker*/) {
  if (commits_ == base::quantity::Count<ResourceCommit>()) {
    CountNotSynced();
  }
  committed_ = committer_(prims_);
  commits_ += base::quantity::Count<ResourceCommit>(1);
}

}  // namespace umbra::render::frontend::delegate
