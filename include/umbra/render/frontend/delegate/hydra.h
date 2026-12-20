// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's side of Hydra (docs/adr/0012-umbra-is-a-hydra-renderer.md): the
// render delegate. The session creates it directly, not as a plugin. The
// render delegate creates the prims, each in a file of its own. Each prim
// converts what it syncs into its host copy. Hydra syncs rprims in parallel,
// each into its own host copy. The render delegate's CommitResources builds
// the change set the devices commit from the host copies. The host copies
// are freed once every device has committed the change set
// (docs/adr/0013-devices-render-from-their-own-memory.md). The frame in
// progress that owns the change set frees them
// (src/render/frontend/session/frames_in_progress.h). This file owns the theory
// of Hydra and of the sync, then commit.
//
// Hydra. Hydra is OpenUSD's rendering framework. It stands between a scene
// and a renderer. The scene is a USD stage, read through a chain of scene
// indices. The renderer sees the scene as prims of a few kinds, not as USD's
// schemas.
// - A render index holds the prims.
// - A render delegate is the renderer's side. It creates a prim of its own
//   for each prim of a type it takes.
// - Hydra calls each prim's Sync when the prim is dirty.
//
// Prims come in three kinds:
// - rprims, the geometry drawn: meshes, curves, points, volumes;
// - sprims, the state the geometry is seen with: cameras, lights,
//   materials;
// - bprims, buffers: the render settings, the render buffers.
//
// A change tracker keeps a mask of dirty bits per prim. Each bit stands for
// one part of the prim: its points, its transform, its primvars, and so on.
// A change to the scene sets the bits, and the prim's Sync clears them. So a
// frame after the first syncs only the prims that changed, and only the
// parts of them that changed.
//
// Sync, then commit. HdEngine::Execute runs one frame in phases. The render
// delegate splits its work along them:
// 1. Sync. Hydra syncs the bprims and the sprims (render settings, cameras,
//    lights, materials). Then it syncs the tasks, then the rprims (meshes),
//    in parallel.
//    a. Each prim pulls from the scene what its dirty bits name. It
//       converts that into its host copy, in umbra's types and units (see
//       include/umbra/render/frontend/scene/host_copy.h). Gf's types become
//       umbra's math types, lengths become meters, and colors become ACEScg.
//    b. A prim writes only its own host copy. So the parallel syncs share
//       nothing and take no lock.
//    c. Between the sprims and the rprims, the render task's Sync runs. It
//       has the render delegate choose what the rprims depend on and the
//       sprims decide. That is the shutter the motion is sampled over
//       (ChooseShutter) and the view the limit surfaces are diced for
//       (ChooseDicing). It also places the lights over that shutter (Place).
//    d. No device reads anything during the sync.
// 2. Commit. Once every prim has synced, Hydra calls CommitResources on one
//    thread. CommitResources sees every prim at once.
//    a. It builds the change set from the host copies and from the ledger,
//       what the devices hold after the last commit. The change set lists
//       the prims added, updated and removed since the last commit, by dense
//       id, with what changed in each.
//    b. Each device commits the change set as it moves to the frame, on its
//       own host thread. Meanwhile the devices still on the frame before
//       render from their own memory (see
//       include/umbra/device/pipeline/frame_render.h).
//    c. A device copies what it needs into its own memory. It builds or
//       updates its render data from that copy.
//    d. Once every device has committed, the frame in progress has the
//       render delegate free every host copy (FreeHostCopies). When some
//       device never commits, the frame in progress frees them before the
//       next frame syncs, at the latest. From then on only the devices'
//       copies exist, and the next frame may sync (see
//       src/render/frontend/session/frames_in_progress.h).
// 3. Render. The render task's Execute hands the frame's render products to
//    the devices, each product through a render pass. The devices render
//    them from their own memory only (see
//    include/umbra/device/pipeline/frame_render.h).
//
// Why two steps, not one. A device renders only from its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). So whatever the
// prims convert must reach every device before a pixel renders.
// - The sync is Hydra's: per prim, in parallel, in an order Hydra chooses.
//   It is the cheapest place to convert each prim. But no prim can see the
//   others there.
// - The commit sees all the prims. It resolves what refers to what: a mesh
//   to its material, an instancer to its prototypes, a dome light to its
//   portals. It assigns the ids every device shares. It gives each device
//   the whole change at once. So a device rebuilds or refits its
//   acceleration structures once per frame, not once per prim.
// - The host copies are freed once every device has committed. So they
//   stay in host memory only for that hand-off.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/bprim.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/instancer.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/resourceRegistry.h>
#include <pxr/imaging/hd/rprim.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/sprim.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>

#include <cstddef>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/film/film_carry.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/frontend/delegate/camera_prim.h"  // IWYU pragma: export
#include "umbra/render/frontend/delegate/instancer.h"
#include "umbra/render/frontend/delegate/light.h"
#include "umbra/render/frontend/delegate/material.h"
#include "umbra/render/frontend/delegate/material_prim.h"
#include "umbra/render/frontend/delegate/mesh_prim.h"  // IWYU pragma: export
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/delegate/render_settings_prim.h"  // IWYU pragma: export
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/delegate/unsupported_prim.h"  // IWYU pragma: export
#include "umbra/render/frontend/ies/ies_tilt.h"
#include "umbra/render/frontend/scene/host_copy.h"
#include "umbra/render/frontend/subdivision/dicing.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// The prims the render delegate synced, by path, as CommitResources sees
// them, and the shutter they were sampled over. The prims' headers come with
// this one, and the commit reads the prims through it. Each map holds every
// live prim of its kind. Hydra owns the prims. The render delegate adds a
// prim as Hydra creates it, and forgets it as Hydra destroys it.
struct SyncedPrims {
  // The shutter the motion of this frame is sampled over, relative to the
  // frame. It is the instant [0, 0] when there is no motion blur (see
  // ChooseShutter).
  scene::Shutter shutter;
  // The view the limit surfaces are diced for (see ChooseDicing).
  subdivision::DicingView dicing;
  // The RenderSettings prims. The commit reads the one the render uses.
  std::map<pxr::SdfPath, const RenderSettingsPrim*> settings;
  // The cameras. The commit reads their host copies, and the render delegate
  // frees them.
  std::map<pxr::SdfPath, CameraPrim*> cameras;
  // The materials, whose host copies the commit reads and the render
  // delegate frees.
  std::map<pxr::SdfPath, MaterialPrim*> materials;
  // The meshes, whose host copies the commit reads and the render delegate
  // frees.
  std::map<pxr::SdfPath, MeshPrim*> meshes;
  // The instancers, which place the meshes' instances. They hold no host
  // copy to free.
  std::map<pxr::SdfPath, const InstancerPrim*> instancers;
  // The rprims of the types umbra does not take, only counted and warned
  // about.
  std::map<pxr::SdfPath, const UnsupportedPrim*> unsupported;
  // The lights, whose host copies the commit reads and the render delegate
  // frees.
  std::map<pxr::SdfPath, LightPrim*> lights;
  // The placed PortalLights that a placed dome light targets. The commit
  // gives only these portals to the devices.
  std::set<pxr::SdfPath> guided_portals;
};

// What a commit gives the host: the render settings, the frame parameters,
// and a description of what it committed. The description feeds the debug
// line that counts the prims. It is built only when the debug log is on.
struct Committed {
  // The render settings committed, which stay on the host. The render task
  // creates the render buffers from them, and the outputs write the files
  // from them.
  RenderSettings settings;
  // The frame parameters: what every device takes besides its render data
  // to render a product of this frame.
  contract::product::FrameParameters frame;
  // The debug line's counts, or empty when the debug log is off.
  std::string description;
  // The change set every device commits as it moves to the frame. It holds
  // views of the host copies, valid until RenderDelegate::FreeHostCopies.
  // The frame in progress that takes the change set calls FreeHostCopies.
  std::shared_ptr<const contract::prim::ChangeSet> changes;
};

// The committer: what commits the host copies of the synced prims to the
// devices. It returns what it gives the host, or the error that stops the
// render. CommitResources calls it once per frame, on Hydra's thread. The
// session's committer builds the change set against the session's ledger
// (see include/umbra/render/frontend/commit/commit.h). The committer is a
// function, not a call into commit.h, so that the render delegate does not own
// the ledger.
using Committer = std::function<std::expected<Committed, base::core::Error>(
    SyncedPrims& prims)>;

// Is the tag of the render delegate's commits, one per CommitResources.
struct ResourceCommit {
  using Rep = std::uint64_t;
};

// The conventions of the stage the render delegate syncs: the length of its
// unit, in meters, and its up axis.
struct StageConventions {
  // The stage's metersPerUnit, above 0. A length of 1 in the stage is that
  // many meters (see include/umbra/render/frontend/delegate/meters.h).
  MetersPerUnit meters_per_unit{1.0};
  // The stage's upAxis, Y or Z. Its opposite is the down direction that the
  // lights' IES profiles tilt from (see
  // include/umbra/render/frontend/ies/ies_tilt.h).
  ies::UpAxis up_axis = ies::UpAxis::kY;
};

// umbra's render delegate, which renders on `devices`.
// - It syncs cameras, render settings, materials, meshes, their instancers,
//   and lights. It scales their lengths by the stage's `conventions`.
// - It inclines the lights from the down direction of the stage's up axis.
// - It binds the meshes to their materials for the full purpose.
// - It counts the rprims and lights of the types umbra does not take. Its
//   prims count their syncs into the counter.
// - The render settings read only one thing from `stage`, the stage Hydra
//   syncs: which render vars author their dataType. Hydra does not tell it.
// - The meshes run ext computations for their points. Those are Hydra's
//   own, neither counted nor committed.
// Hydra creates and destroys the prims on one thread. The prims live for
// the whole render. Each HdEngine::Execute syncs the prims that changed since
// the last one, and commits them.
class RenderDelegate final : public pxr::HdRenderDelegate {
 public:
  RenderDelegate(SyncCounter& counter UMBRA_LIFETIMEBOUND,
                 const pxr::UsdStage& stage UMBRA_LIFETIMEBOUND,
                 StageConventions conventions, Committer committer,
                 std::span<device::pipeline::Device* const> devices
                     UMBRA_LIFETIMEBOUND);
  RenderDelegate(const RenderDelegate&) = delete;
  RenderDelegate& operator=(const RenderDelegate&) = delete;
  RenderDelegate(RenderDelegate&&) = delete;
  RenderDelegate& operator=(RenderDelegate&&) = delete;
  ~RenderDelegate() override;

  // The prims Hydra created and syncs: the total of the sync's phase. Cheap:
  // the sum of the maps' sizes.
  [[nodiscard]] std::size_t PrimCount() const;

  // The render tags of the rprims to sync: the purposes the settings
  // include, once synced. The purpose "default" becomes Hydra's "geometry".
  // Empty when `settings` has not synced.
  [[nodiscard]] pxr::TfTokenVector RenderTags(
      const pxr::SdfPath& settings) const;

  // Chooses the shutter the rprims are sampled over, once the settings and
  // the cameras are synced. It is the shutter of the settings' camera. It is
  // the instant [0, 0] when the settings disable motion blur, the camera is
  // not synced, or its shutter spans no interval. The lights that synced
  // before are placed over the shutter. The rprims and the instancers that
  // sync after are sampled over it.
  void ChooseShutter(const pxr::SdfPath& settings);

  // Chooses the view the subdivided meshes are diced for, once the shutter
  // is chosen. The view holds the settings' camera over the shutter and its
  // image, and the settings' dicing rate. The image is the largest of those
  // of the products that see through the camera. When the view changes,
  // every refined mesh is refined again in parallel
  // (MeshPrim::RefineForView). Hydra cannot be asked to sync the meshes: it
  // takes no invalidation while it syncs.
  void ChooseDicing(const pxr::SdfPath& settings);

  // Places the lights that synced since the last commit over the chosen
  // shutter. It hides those whose render tag is not in `render_tags`. Then
  // it finds the portals the domes guide. A portal may become guided, or
  // stop being guided. Then Place reads again the lights the commit needs,
  // if they did not sync: the portal, when it becomes guided, and the placed
  // domes that target it.
  void Place(const pxr::TfTokenVector& render_tags);

  // The devices every frame is committed to and rendered on.
  [[nodiscard]] std::span<device::pipeline::Device* const> devices() const {
    return devices_;
  }

  // What carries each product's host films from a product frame to the next
  // frame of the product. The render passes begin and end their films in
  // it. The render task says how many products each frame has.
  [[nodiscard]] contract::film::FilmCarry& film_carry() UMBRA_LIFETIMEBOUND {
    return film_carry_;
  }

  // What CommitResources committed, or its error. Empty before a commit, or
  // once taken. The render task takes it into the frame in progress.
  [[nodiscard]] std::optional<std::expected<Committed, base::core::Error>>
  TakeCommitted();

  // Meshes, and the curves, points and volumes that the render delegate
  // only counts.
  [[nodiscard]] const pxr::TfTokenVector& GetSupportedRprimTypes()
      const override;
  // Cameras, materials, ext computations and UsdLux's lights.
  [[nodiscard]] const pxr::TfTokenVector& GetSupportedSprimTypes()
      const override;
  // The render settings only. The render task creates its render buffers
  // itself, outside the render index.
  [[nodiscard]] const pxr::TfTokenVector& GetSupportedBprimTypes()
      const override;
  // "full". umbra renders final images, so meshes bind the material of the
  // full purpose, else that of all purposes.
  [[nodiscard]] pxr::TfToken GetMaterialBindingPurpose() const override;
  // The material networks umbra reads: see
  // include/umbra/render/frontend/delegate/material.h.
  [[nodiscard]] pxr::TfTokenVector GetMaterialRenderContexts() const override;
  [[nodiscard]] pxr::TfTokenVector GetShaderSourceTypes() const override;
  [[nodiscard]] pxr::HdResourceRegistrySharedPtr GetResourceRegistry()
      const override;
  // umbra's RenderPass, on the delegate's devices (see
  // include/umbra/render/frontend/delegate/render_pass.h).
  pxr::HdRenderPassSharedPtr CreateRenderPass(
      pxr::HdRenderIndex* index,
      const pxr::HdRprimCollection& collection) override;
  // The prims. Each is added to its map of prims_ as it is created, and
  // forgotten as it is destroyed. A type umbra does not take gives null.
  // The fallback prims, and hdsi's fallback render settings, stay out of
  // prims_. They stand for no prim of the stage and are never committed.
  pxr::HdInstancer* CreateInstancer(pxr::HdSceneDelegate* delegate,
                                    const pxr::SdfPath& prim_id) override;
  void DestroyInstancer(pxr::HdInstancer* instancer) override;
  pxr::HdRprim* UMBRA_NULLABLE CreateRprim(
      const pxr::TfToken& type_id, const pxr::SdfPath& prim_id) override;
  void DestroyRprim(pxr::HdRprim* rprim) override;
  pxr::HdSprim* UMBRA_NULLABLE CreateSprim(
      const pxr::TfToken& type_id, const pxr::SdfPath& prim_id) override;
  pxr::HdSprim* UMBRA_NULLABLE
  CreateFallbackSprim(const pxr::TfToken& type_id) override;
  void DestroySprim(pxr::HdSprim* sprim) override;
  pxr::HdBprim* UMBRA_NULLABLE CreateBprim(
      const pxr::TfToken& type_id, const pxr::SdfPath& prim_id) override;
  pxr::HdBprim* UMBRA_NULLABLE
  CreateFallbackBprim(const pxr::TfToken& type_id) override;
  void DestroyBprim(pxr::HdBprim* bprim) override;
  // The commit: see the file's description. On the first frame, it counts
  // the rprims Hydra did not sync first, so that the phase completes. Then
  // it calls the committer, and keeps what the committer gives for
  // TakeCommitted. The host copies stay until FreeHostCopies.
  void CommitResources(pxr::HdChangeTracker* tracker) override;

  // Frees the host copies of every prim, before the next sync. It runs once
  // every device has committed the change set that views them, or once no
  // device will. The frames in progress call it, on the thread of the last
  // device to commit or on the calling thread
  // (src/render/frontend/session/frames_in_progress.h).
  void FreeHostCopies();

 private:
  // The shutter of `settings`: see ChooseShutter.
  [[nodiscard]] scene::Shutter ShutterOf(const pxr::SdfPath& settings) const;
  // The dicing view of `settings`: see ChooseDicing.
  [[nodiscard]] subdivision::DicingView DicingOf(
      const pxr::SdfPath& settings) const;
  // Counts the rprims Hydra did not sync into the counter's phase. The phase
  // then ends complete.
  void CountNotSynced();
  // Finds the portals the domes guide: see Place.
  void GuidePortals(const pxr::TfTokenVector& render_tags);
  // Reads again the placed lights that target `portal`, if they did not
  // sync.
  void ReadDomesAgain(const pxr::SdfPath& portal,
                      const pxr::TfTokenVector& render_tags);

  // What the prims count their syncs into. It outlives the render delegate.
  SyncCounter* counter_;
  // The stage Hydra syncs. The render settings read the dataType of their
  // render vars from it. It outlives the render delegate.
  const pxr::UsdStage* stage_;
  // The stage's conventions: see StageConventions.
  MetersPerUnit meters_per_unit_;
  ies::UpAxis up_axis_;
  // Called by each CommitResources.
  Committer committer_;
  // The devices every render pass renders on. They outlive the render
  // delegate.
  std::span<device::pipeline::Device* const> devices_;
  // Hydra's resource registry, which umbra leaves empty. The devices hold
  // the resources, in their own memory.
  pxr::HdResourceRegistrySharedPtr registry_;
  // Every live prim, and the shutter and view of this frame.
  SyncedPrims prims_;
  // The commits so far. It is 0 until the first frame commits. The first
  // commit counts the rprims not synced.
  base::quantity::Count<ResourceCommit> commits_;
  // What the last CommitResources gave, until TakeCommitted takes it.
  std::optional<std::expected<Committed, base::core::Error>> committed_;
  // See film_carry(). It frees the films' memory as the render delegate
  // goes, at the end of the run.
  contract::film::FilmCarry film_carry_;
};

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
