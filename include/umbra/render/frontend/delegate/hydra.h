// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's render delegate: the side of umbra that Hydra talks to. This file
// owns what Hydra is, and why each frame has a sync and then a commit.
//
// The problem. The scene that umbra renders is a USD stage. USD (Universal
// Scene Description) is Pixar's scene format, and a stage is a scene as USD
// opens it. A stage is a tree of prims, and each prim is one thing of the
// scene, such as a mesh, a lamp or a camera. A stage may be spread over many
// files. Some of them override others, and a prim may stand for a thousand
// copies of another. If umbra read the stage itself, it would have to work all
// of that out. And from one frame to the next, it would have to find out what
// moved, or read everything again.
//
// Hydra. Hydra is the part of OpenUSD, Pixar's library for USD, that stands
// between a scene and a renderer. It reads the stage, and tells the renderer
// what there is to render and what changed. The scene goes through these
// objects:
//
//   USD stage ──▶ scene indices ──▶ render index ──▶ render delegate
//                (Hydra's)         (Hydra's)        (umbra's)
//
// - A scene index gives the scene as prims with their data. Several form a
//   chain, and each one changes a part of what it gets from the one before. One
//   of the chain, for example, turns spheres and cubes into meshes
//   (src/render/frontend/delegate/scene_index.h).
// - The render index holds the prims that are rendered.
// - The render delegate is the renderer's part. For each prim of a type that it
//   takes, Hydra asks it to create an object of its own. In this module that
//   object is called a prim too: MeshPrim, LightPrim and so on.
// - A prim gets its data from a scene delegate. That is an object of Hydra's
//   with one function for each kind of data, such as the transform of a prim or
//   the points of a mesh.
//
// The session creates umbra's render delegate directly
// (docs/adr/0012-umbra-is-a-hydra-renderer.md). It is no plugin that another
// program could load.
//
// Three kinds of prim. Hydra sorts them by their part in the image:
//
// - An rprim is something to draw: a mesh, a curve, a cloud of points, a
//   volume.
// - An sprim is what the rprims are seen with: a camera, a light, a material.
// - A bprim is a buffer or a setting. umbra takes one type, the render
//   settings.
//
// Dirty bits. Hydra calls a prim's Sync to have it read its data. It passes a
// set of dirty bits, one for each part of the prim: its points, its transform,
// its colors and so on. A bit that is set means that this part changed. In the
// first frame, all of them are. If only one ball moves in the second frame,
// Hydra syncs that ball alone, with the bit of its transform. Sync clears the
// bits as it is done.
//
// Two steps. umbra renders on several devices at once, and each device reads
// only its own memory (include/umbra/device/pipeline/device.h). So every device
// has to receive what the prims read, before it renders the frame. umbra does
// that in two steps, the sync and then the commit:
//
//   sync     mesh ──▶ host copy ┐
//            mesh ──▶ host copy ┼──▶ commit ──▶ change set ─┬─▶ device 0
//            lamp ──▶ host copy ┘                           └─▶ device 1
//
// The sync alone could not do it. Hydra syncs each prim by itself, in an order
// of its own, and the meshes in parallel. A prim sees only its own data there.
// The commit runs once every prim has synced, so it sees them all. It finds
// what each prim refers to: a mesh its material, a dome light its portals. It
// gives each prim the id that every device knows it by. And a device gets the
// whole change at once, so it updates its search structures once for the frame
// and not once for each prim.
//
// The steps of a frame. HdEngine::Execute is Hydra's function that runs one
// frame:
//
// 1. Sync. The prims that changed convert their data into host copies, which
//    hold umbra's own types and units
//    (include/umbra/render/frontend/scene/host_copy.h). Lengths become meters,
//    and colors become ACEScg.
//    a. The bprims sync first, then the sprims. They are the render settings,
//       the cameras, the materials and the lights.
//    b. The render task syncs next (src/render/frontend/session/render_task.h).
//       It has the render delegate choose what the meshes depend on.
//       ChooseShutter chooses the time that the motion is sampled over.
//       ChooseDicing chooses the view that smooth surfaces are cut into
//       triangles for. Place puts the lights where they are over that time.
//    c. The rprims sync last, in parallel. Each writes only its own host copy,
//       so they need no lock among them.
// 2. Commit. Hydra calls CommitResources, on one thread. The committer builds
//    the change set: the list of the prims added, changed and removed since the
//    last commit (include/umbra/contract/prim/change_set.h). It compares the
//    prims with the ledger, the record of what the devices hold
//    (include/umbra/render/frontend/commit/ledger.h). The change set holds no
//    copy of the prims' data, only views of the host copies.
// 3. Prepare. The render task's Execute prepares each image of the frame
//    (include/umbra/render/frontend/delegate/render_pass.h). It gives them,
//    with the change set, to the frame in progress. HdEngine::Execute then
//    returns.
//
// The session then hands the frame to the devices. Each device commits the
// change set on a thread of its own, as it moves to the frame. It copies what
// it needs into its own memory, and then renders from there alone
// (include/umbra/device/pipeline/frame_render.h). Until then it may still
// render the frame before.
//
// The life of a host copy. The host copies of a large scene are large, and no
// one needs them once the devices have theirs. So they are freed as soon as
// every device has committed
// (docs/adr/0013-devices-render-from-their-own-memory.md). FreeHostCopies frees
// them, and the frame in progress that owns the change set calls it. If a
// device never commits, that happens before the next frame syncs, at the latest
// (src/render/frontend/session/frames_in_progress.h).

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

// The prims that the render delegate synced, by path, and the shutter they were
// sampled over. The commit reads the prims through it, and the prims' headers
// come with this one. Each map holds every live prim of its kind. Hydra owns
// the prims. The render delegate adds a prim as Hydra creates it, and forgets
// it as Hydra destroys it.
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
  // The placed PortalLights that a placed dome light targets. A portal is an
  // opening, such as a window, that a dome's light comes in through
  // (include/umbra/contract/prim/light.h). The commit gives only these portals
  // to the devices.
  std::set<pxr::SdfPath> guided_portals;
};

// What a commit gives the host: the render settings, the frame parameters, the
// change set, and a description of what it committed.
struct Committed {
  // The render settings committed, which stay on the host. The render task
  // creates the render buffers from them, and the outputs write the files
  // from them.
  RenderSettings settings;
  // The frame parameters: what every device takes besides its render data
  // to render a product of this frame.
  contract::product::FrameParameters frame;
  // How many prims were committed, for the debug log. It is empty when that log
  // is off.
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
// - It takes cameras, render settings, materials, meshes, their instancers, and
//   lights. It scales their lengths by the stage's `conventions`.
// - It measures how far a light is tilted from the stage's down direction, the
//   opposite of its up axis.
// - A stage may bind one material for previews and another for final images.
//   The meshes take the one for final images, whose purpose USD names "full".
// - It counts the rprims and lights of the types umbra does not take. Its prims
//   count their syncs into the counter.
// - It reads only one thing from `stage` itself: which render vars author their
//   dataType. Hydra does not tell it.
// - An ext computation is a calculation that Hydra runs for a prim, such as the
//   points of a character's skin from its bones. The meshes run those of their
//   points. They are Hydra's own, and are neither counted nor committed.
// Hydra creates and destroys the prims on one thread. The prims live for the
// whole render. Each HdEngine::Execute syncs the prims that changed since the
// last one, and commits them.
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

  // The render tags of the rprims to sync. USD gives each prim a purpose:
  // default, render, proxy or guide. A proxy, for example, is a simple stand-in
  // for a heavy model. Hydra calls the purpose a render tag, and names
  // "default" as "geometry". These are the tags of the purposes that the
  // settings include. Empty when `settings` has not synced.
  [[nodiscard]] pxr::TfTokenVector RenderTags(
      const pxr::SdfPath& settings) const;

  // Chooses the shutter the rprims are sampled over, once the settings and
  // the cameras are synced. It is the shutter of the settings' camera. It is
  // the instant [0, 0] when the settings disable motion blur, the camera is
  // not synced, or its shutter spans no interval. The lights that synced
  // before are placed over the shutter. The rprims and the instancers that
  // sync after are sampled over it.
  void ChooseShutter(const pxr::SdfPath& settings);

  // Chooses the view that the subdivided meshes are diced for, once the shutter
  // is chosen. To dice a smooth surface is to cut it into triangles small
  // enough for the view (include/umbra/render/frontend/subdivision/dicing.h).
  // The view holds the settings' camera over the shutter and its image, and the
  // settings' dicing rate. The image is the largest of those of the products
  // that see through the camera. When the view changes, every refined mesh is
  // refined again in parallel (MeshPrim::RefineForView). Hydra cannot be asked
  // to sync the meshes: it takes no invalidation while it syncs.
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
  // forgotten as it is destroyed. A type umbra does not take gives null. A
  // fallback prim is one that Hydra creates by itself, with default values, for
  // a type and not for a prim of the stage. The fallback prims, and hdsi's
  // fallback render settings, stay out of prims_ and are never committed.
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
  // The commit: see the file's description. On the first frame, it first counts
  // the rprims that Hydra did not sync, so that the phase's count completes.
  // Then it calls the committer, and keeps what the committer gives for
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
