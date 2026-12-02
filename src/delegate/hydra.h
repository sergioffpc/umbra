// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's side of Hydra (docs/adr/0012-umbra-is-a-hydra-renderer.md): the
// render delegate, created directly rather than as a plugin, which creates
// the prims, each in a file of its own, that convert what they sync into
// their host copies. Hydra syncs rprims in parallel, each into its own prim.
// The delegate's CommitResources builds the change set the devices commit
// from the host copies, which are freed once every device has committed it
// (docs/adr/0013-devices-render-from-their-own-memory.md); the frame in
// progress that owns the change set frees them
// (src/delegate/frames_in_progress.h).
//
// Hydra. Hydra is OpenUSD's rendering framework: it stands between a scene
// (a USD stage, read through a chain of scene indices) and a renderer, so
// that a renderer sees the scene as prims of a few kinds rather than as
// USD's schemas. A render index holds the prims; a render delegate, the
// renderer's side, creates a prim of its own for each prim of a type it
// takes, and Hydra calls each prim's Sync when it is dirty. There are three
// kinds: rprims, the geometry drawn (meshes, curves, points, volumes);
// sprims, the state the geometry is seen with (cameras, lights,
// materials); and bprims, buffers (the render settings, the render
// buffers). A change tracker keeps per prim a mask of dirty bits, one per
// part of it (its points, its transform, its primvars, ...), set when the
// scene changes and cleared by the prim's Sync, so that a frame after the
// first syncs only the prims, and only the parts of them, that changed.
//
// Sync, then commit. HdEngine::Execute runs one frame in phases, and the
// delegate splits its work along them:
//
// 1. Sync. Hydra syncs the bprims and the sprims (render settings, cameras,
//    lights, materials), then the tasks, then the rprims (meshes), these in
//    parallel. Each prim pulls from the scene what its dirty bits name and
//    converts it into its host copy, in umbra's types and units (see
//    src/delegate/host_copy.h): Gf's types become Imath's, lengths become
//    meters, colors become ACEScg. A prim writes only its own host copy,
//    so the parallel syncs share nothing and take no lock. Between the
//    sprims and the rprims, the render task's Sync has the delegate choose
//    what the rprims depend on and the sprims decide: the shutter the
//    motion is sampled over (ChooseShutter), the view the limit surfaces
//    are diced for (ChooseDicing), and the lights placed over that shutter
//    (Place). No device reads anything during the sync.
// 2. Commit. Once every prim has synced, Hydra calls CommitResources, on
//    one thread, which sees every prim at once. It builds the change set
//    (the prims added, updated and removed since the last commit, by dense
//    id, with what changed in each) from the host copies and from what the
//    devices hold after the last commit. Each device commits it as it moves
//    to the frame, on its own host thread, while the devices still on the
//    frame before render from their own memory (see
//    src/delegate/frame_render.h): it copies what it needs
//    into its own memory and builds or updates its render data from it.
//    Once every device has, the frame in progress has the delegate free
//    every host copy (FreeHostCopies), as it does, at the latest, before
//    the next frame syncs when some device never commits it: from there on
//    only the devices' copies exist, and the next frame may sync (see
//    src/delegate/frames_in_progress.h).
// 3. Render. The render task's Execute hands the frame's render products
//    to the devices, each through a render pass, which render them from
//    their own memory only (see src/delegate/frame_render.h).
//
// Why two steps rather than one. A device renders only from its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md), so whatever the
// prims convert must reach every device before a pixel renders. The sync
// is Hydra's: per prim, in parallel, in an order Hydra chooses, which is
// the cheapest place to convert each prim but where no prim can see the
// others. The commit sees them all: it resolves what refers to what (a
// mesh to its material, an instancer to its prototypes, a dome light to
// its portals), assigns the ids every device shares, and gives each device
// the whole change at once, so that it rebuilds or refits its acceleration
// structures once per frame rather than once per prim. Freeing the host
// copies once every device has committed keeps them in host memory only for
// that hand-off.

#ifndef UMBRA_DELEGATE_HYDRA_H_
#define UMBRA_DELEGATE_HYDRA_H_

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

#include "camera_prim.h"  // IWYU pragma: export
#include "dicing.h"
#include "host_copy.h"
#include "ies_tilt.h"
#include "instancer.h"
#include "light.h"
#include "material.h"
#include "mesh_prim.h"             // IWYU pragma: export
#include "render_settings_prim.h"  // IWYU pragma: export
#include "sync_counter.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/frame_parameters.h"
#include "unsupported_prim.h"  // IWYU pragma: export

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The prims the delegate synced, by path, as CommitResources sees them, and
// the shutter they were sampled over. Their headers come with this one,
// which the commit reads them through.
// Each map holds every live prim of its kind, Hydra's to own: the delegate
// adds a prim as Hydra creates it and forgets it as Hydra destroys it.
struct SyncedPrims {
  // The shutter the motion of this frame is sampled over, relative to the
  // frame; empty when there is no motion blur (see ChooseShutter).
  host::Shutter shutter;
  // The view the limit surfaces are diced for (see ChooseDicing).
  DicingView dicing;
  // The RenderSettings prims; the commit reads the one the render uses.
  std::map<pxr::SdfPath, const RenderSettingsPrim*> settings;
  // The cameras, whose host copies the commit reads and the delegate frees.
  std::map<pxr::SdfPath, CameraPrim*> cameras;
  // The materials, as above.
  std::map<pxr::SdfPath, MaterialPrim*> materials;
  // The meshes, as above.
  std::map<pxr::SdfPath, MeshPrim*> meshes;
  // The instancers, which place the meshes' instances; they hold no host
  // copy to free.
  std::map<pxr::SdfPath, const InstancerPrim*> instancers;
  // The rprims of the types umbra does not take, only counted and warned
  // about.
  std::map<pxr::SdfPath, const UnsupportedPrim*> unsupported;
  // The lights, as the cameras.
  std::map<pxr::SdfPath, LightPrim*> lights;
  // The PortalLights placed that a dome light placed targets: those
  // committed.
  std::set<pxr::SdfPath> guided_portals;
};

// What a commit gives the host: the render settings, the parameters of the
// frame, and a description of what it committed, for the debug line that
// counts the prims, built only when the debug log is on, and empty
// otherwise.
struct Committed {
  // The render settings committed, which stay on the host: the render task
  // creates the render buffers and the outputs write the files from them.
  RenderSettings settings;
  // What every device takes besides its render data to render a product of
  // this frame.
  device::FrameParameters frame;
  // The debug line's counts, or empty when the debug log is off.
  std::string description;
  // The change set every device commits as it moves to the frame: views of
  // the host copies, valid until RenderDelegate::FreeHostCopies, which the
  // frame in progress that takes it calls.
  std::shared_ptr<const device::ChangeSet> changes;
};

// What commits the host copies of the synced prims to the devices: what it
// gives the host, or the error that stops the render. CommitResources calls
// it once per frame, on Hydra's thread; the session's builds the change set
// against its ledger (see src/delegate/commit.h). A function rather than a
// call into commit.h, so that the delegate does not own the ledger.
using Committer =
    std::function<std::expected<Committed, core::Error>(SyncedPrims& prims)>;

// The conventions of the stage the delegate syncs: the length of its unit, in
// meters, and its up axis.
struct StageConventions {
  // The stage's metersPerUnit, above 0: a length of 1 in the stage is that
  // many meters (see src/delegate/meters.h).
  double meters_per_unit = 1.0;
  // The stage's upAxis, Y or Z; its opposite is the down direction the
  // lights' IES profiles tilt from (see src/delegate/ies_tilt.h).
  UpAxis up_axis = UpAxis::kY;
};

// umbra's render delegate, which renders on `devices`. It syncs cameras, render
// settings, materials, meshes and their instancers, and lights, with their
// lengths scaled by the stage's `conventions`, the lights inclined from the
// down direction of its up axis, and the meshes bound to their materials for
// the full purpose, and counts the rprims and lights of the types umbra does
// not take; its prims count their syncs into the counter. The render settings
// read from `stage`, the stage Hydra syncs, only which render vars author
// their dataType, which Hydra does not tell. Its ext computations, which the
// meshes run for their points, are Hydra's own, neither counted nor
// committed. Hydra creates and destroys its prims on one
// thread. The prims live for the whole render: each HdEngine::Execute syncs
// those that changed since the last, and commits them.
class RenderDelegate final : public pxr::HdRenderDelegate {
 public:
  RenderDelegate(SyncCounter& counter UMBRA_LIFETIMEBOUND,
                 const pxr::UsdStage& stage UMBRA_LIFETIMEBOUND,
                 StageConventions conventions, Committer committer,
                 std::span<device::Device* const> devices UMBRA_LIFETIMEBOUND);
  RenderDelegate(const RenderDelegate&) = delete;
  RenderDelegate& operator=(const RenderDelegate&) = delete;
  RenderDelegate(RenderDelegate&&) = delete;
  RenderDelegate& operator=(RenderDelegate&&) = delete;
  ~RenderDelegate() override;

  // The prims Hydra created, which it syncs: the total of the phase. Cheap:
  // the sum of the maps' sizes.
  [[nodiscard]] std::size_t PrimCount() const;

  // The render tags of the rprims to sync: the purposes the settings
  // include, once synced, with "default" as Hydra's "geometry". Empty when
  // `settings` has not synced.
  [[nodiscard]] pxr::TfTokenVector RenderTags(
      const pxr::SdfPath& settings) const;

  // Chooses the shutter the rprims are sampled over, once the settings and
  // the cameras are synced: that of the settings' camera, or none when the
  // settings disable motion blur, the camera is not synced or its shutter
  // spans no interval. The lights that synced before it are placed over it,
  // and the rprims and the instancers that sync after it are sampled over it.
  void ChooseShutter(const pxr::SdfPath& settings);

  // Chooses the view the subdivided meshes are diced for, once the shutter
  // is chosen: the settings' camera over the shutter, its image, the
  // largest of those of the products that see through it, and the settings'
  // dicing rate. When the view changes, every refined mesh is refined again
  // (MeshPrim::RefineForView), in parallel. Hydra cannot be asked to sync
  // them: it takes no invalidation while it syncs.
  void ChooseDicing(const pxr::SdfPath& settings);

  // Places the lights that synced since the last commit over the shutter
  // chosen, hiding those whose render tag is not in `render_tags`, then
  // finds the portals the domes guide. When a portal becomes guided, or no
  // longer is, the lights the commit needs are read again, if they did not
  // sync: the portal, when it becomes guided, and the placed domes that
  // target it.
  void Place(const pxr::TfTokenVector& render_tags);

  // The devices every frame is committed to and rendered on.
  [[nodiscard]] std::span<device::Device* const> devices() const {
    return devices_;
  }

  // What CommitResources committed, or its error; none before, or once
  // taken. The render task takes it into the frame in progress.
  [[nodiscard]] std::optional<std::expected<Committed, core::Error>>
  TakeCommitted();

  // Meshes, and the curves, points and volumes it only counts.
  [[nodiscard]] const pxr::TfTokenVector& GetSupportedRprimTypes()
      const override;
  // Cameras, materials, ext computations and UsdLux's lights.
  [[nodiscard]] const pxr::TfTokenVector& GetSupportedSprimTypes()
      const override;
  // The render settings only: the render task creates its render buffers
  // itself, outside the render index.
  [[nodiscard]] const pxr::TfTokenVector& GetSupportedBprimTypes()
      const override;
  // "full": umbra renders final images, so meshes bind the material of the
  // full purpose, else that of all purposes.
  [[nodiscard]] pxr::TfToken GetMaterialBindingPurpose() const override;
  // The material networks umbra reads: see src/delegate/material.h.
  [[nodiscard]] pxr::TfTokenVector GetMaterialRenderContexts() const override;
  [[nodiscard]] pxr::TfTokenVector GetShaderSourceTypes() const override;
  [[nodiscard]] pxr::HdResourceRegistrySharedPtr GetResourceRegistry()
      const override;
  // umbra's RenderPass, on the delegate's devices (see
  // src/delegate/render_pass.h).
  pxr::HdRenderPassSharedPtr CreateRenderPass(
      pxr::HdRenderIndex* index,
      const pxr::HdRprimCollection& collection) override;
  // The prims, each added to its map of prims_ as it is created and
  // forgotten as it is destroyed. A type umbra does not take gives null.
  // The fallback prims, and hdsi's fallback render settings, are kept out
  // of prims_: they stand for no prim of the stage and are never committed.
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
  // The commit: see the file's description. On the first frame, counts the
  // rprims Hydra did not sync first, so that the phase completes. Then calls
  // the committer and keeps what it gives for TakeCommitted; the host
  // copies stay until FreeHostCopies.
  void CommitResources(pxr::HdChangeTracker* tracker) override;

  // Frees the host copies of every prim, once every device has committed
  // the change set that views them, or none will; before the next sync. The
  // frames in progress call it, on the thread of the last device to commit,
  // or on the calling thread (src/delegate/frames_in_progress.h).
  void FreeHostCopies();

 private:
  // The shutter of `settings`: see ChooseShutter.
  [[nodiscard]] host::Shutter ShutterOf(const pxr::SdfPath& settings) const;
  // The dicing view of `settings`: see ChooseDicing.
  [[nodiscard]] DicingView DicingOf(const pxr::SdfPath& settings) const;
  // Counts the rprims Hydra did not sync into the counter's phase, which then
  // ends complete.
  void CountNotSynced();
  // Finds the portals the domes guide: see Place.
  void GuidePortals(const pxr::TfTokenVector& render_tags);
  // Reads again the placed lights that target `portal`, if they did not
  // sync.
  void ReadDomesAgain(const pxr::SdfPath& portal,
                      const pxr::TfTokenVector& render_tags);

  // What the prims count their syncs into; outlives the delegate.
  SyncCounter* counter_;
  // The stage Hydra syncs, which the render settings read the dataType of
  // their render vars from; outlives the delegate.
  const pxr::UsdStage* stage_;
  // The stage's conventions: see StageConventions.
  double meters_per_unit_;
  UpAxis up_axis_;
  // Called by each CommitResources.
  Committer committer_;
  // The devices every render pass renders on; they outlive the delegate.
  std::span<device::Device* const> devices_;
  // Hydra's resource registry, which umbra leaves empty: the devices hold
  // its resources, in their own memory.
  pxr::HdResourceRegistrySharedPtr registry_;
  // Every live prim, and the shutter and view of this frame.
  SyncedPrims prims_;
  // The commits so far: 0 until the first frame commits, when the rprims
  // not synced are counted.
  std::size_t commits_ = 0;
  // What the last CommitResources gave, until TakeCommitted takes it.
  std::optional<std::expected<Committed, core::Error>> committed_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_HYDRA_H_
