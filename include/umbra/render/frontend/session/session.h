// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The session: what a render node opens to render a scene, frame by frame. This
// file owns what a session is, and what a render plan is.
//
// Where the scene comes from. A scene is a set of USD files. OpenUSD, the
// library that reads them, combines them into one tree, the stage. Each thing
// in the tree is a prim: a mesh, a light, a camera
// (include/umbra/base/bridge/usd/stage.h). A render node is the process of
// umbra that renders the stage on its machine's devices, the CPU's cores and
// the GPUs (include/umbra/device/pipeline/device.h). A frame is the stage at
// one moment, its time code (include/umbra/base/quantity/time_code.h). An
// animation is many frames.
//
// The problem. Two frames in a row are nearly the same. In a shot of 100 frames
// where a ball rolls over a floor, only the ball moves. If umbra rendered each
// frame from nothing, it would read the same files and convert the same floor
// 100 times.
//
// The solution. A session opens the stage once, and keeps it open until the
// last frame. The first frame converts every prim. Each later frame converts
// only what changed since the frame before: here, the place of the ball. The
// devices keep the rest in their own memory.
//
// The steps of a frame:
//
// 1. The sync. OpenUSD's part for renderers is called Hydra. It finds which
//    prims changed, and asks umbra's render delegate to read them. Each prim
//    converts itself into a host copy, its data in umbra's own form
//    (include/umbra/render/frontend/delegate/hydra.h). No device takes part.
// 2. The commit. Every device takes over what changed, from the host copies
//    into its own memory
//    (docs/adr/0013-devices-render-from-their-own-memory.md).
// 3. The render. The devices render the frame's render products. A render
//    product is one image file. It holds render vars, each one quantity per
//    pixel, such as the color or the depth
//    (include/umbra/contract/product/render_vars.h).
// 4. The finish. Once every device is done, the session keeps the frame's
//    figures and drops the rest of the frame.
//
// One frame ahead. The sync runs on the CPU and may take long, and the devices
// would wait for it at every frame. So the session syncs a frame while the
// devices still render the one before
// (docs/adr/0036-frames-render-one-after-another.md):
//
//   host     0000C··11111·······FC··22222·······FC··33333
//   devices  ·····cc000000000000··cc111111111111··cc222222
//
//   digit  the host syncs that frame, or the devices render it
//   C      CommitFrame hands the synced frame to the devices
//   c      the devices commit the frame
//   F      FinishFrame ends the frame that the devices rendered
//   ·      waits
//
// The host syncs frame 1 while the devices render frame 0. A device never sees
// frame 1 before the render node commits it. The render node does so once its
// coordinator node announces the frame. The coordinator node is the process
// that directs the render.
//
// What leaves the session. The coordinator node also hands out the work. Each
// product takes its sample passes, one sample of every pixel each, from the
// ProductPasses that the session is given. The images go back the same way, as
// partial films (include/umbra/contract/pass/product_passes.h). The coordinator
// node adds up the partial films of all render nodes and writes the files. The
// session does none of that (docs/adr/0035-only-the-render-node-renders.md).
//
// Render plans. Opening a large stage in full takes long. Before that, umbra
// has to know which files the render writes, and for which frames: the files of
// an earlier run may be there. A render plan says so. ReadRenderPlan reads it
// without the payloads, the parts of the stage that a program may leave out
// until it needs them. So a mistake shows at once, and not after the load.
//
// OpenUSD stays inside. No OpenUSD type and no exception leaves the session. An
// exception of OpenUSD comes back as an error of kInternal
// (include/umbra/render/frontend/delegate/edge.h). What the session logs is
// under the log's component usd, and each device's lines under device.

#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/usd/settings_prim.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/crop.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/session/frame_estimate.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

// How OpenSession loads a stage.
struct LoadOptions {
  // The path of the RenderSettings prim to render with. That prim names the
  // camera and the render products of the render
  // (include/umbra/base/bridge/usd/render_settings.h). Empty selects the one
  // that the stage itself names, in its renderSettingsPrimPath.
  std::string settings;
  // Where the products' sample passes come from, and where their partial
  // films go (include/umbra/contract/pass/product_passes.h). The render node
  // owns this object, which outlives the session. Its coordinator node hands
  // the passes out. It is null for a session that only estimates its frames
  // (Session::EstimateFrame), and renders none.
  contract::pass::ProductPasses* UMBRA_NULLABLE passes;
  // The path along which the devices number the image tiles of every product
  // (include/umbra/contract/product/image_tiles.h). The render node gets it
  // with the run, from the coordinator node, which read it from the
  // RenderSettings prim.
  contract::product::ImageTileOrder image_tile_order =
      contract::product::ImageTileOrder::kHilbert;
  // The rectangle of the image that the run renders, if it has one
  // (include/umbra/contract/product/crop.h). The render node gets it from the
  // coordinator node with the run, beside the image tile order.
  std::optional<contract::product::Crop> crop = std::nullopt;
};

// The time codes a stage's animation spans, both included.
struct TimeCodes {
  // The first time code; at most end.
  base::quantity::TimeCode start{0.0};
  // The last time code.
  base::quantity::TimeCode end{0.0};
};

// A render var and a render product as authored. `product` owns the types;
// they are named here as the render plan gives them.
using contract::product::PlannedProduct;
using contract::product::PlannedVar;

// The render plan: which files a render of the stage writes, and which time
// codes the stage spans. It is read before the stage is loaded. The product's
// names are as the stage gives them. A name with a frame number in it, such as
// "beauty.$F4.exr", gives each frame a file of its own.
struct RenderPlan {
  // The name of the RenderSettings prim the render uses: the last element of
  // its path, "final" for /Render/final.
  std::string settings;
  // The path of the RenderSettings prim: "/Render/final".
  std::string settings_path;
  // The products of the settings, in their order. Empty for settings
  // without products. Such settings have an implicit product, whose file
  // always holds the frame.
  std::vector<PlannedProduct> products;
  // The stage's startTimeCode and endTimeCode. When the stage authors only
  // one, it serves as both. When the stage authors neither, this is empty.
  std::optional<TimeCodes> time_codes;
};

// A layer of the stage, as a digest of its contents reads it. `provenance` owns
// the type; it is named here as the session gives it
// (include/umbra/contract/provenance/stage_identity.h).
using contract::provenance::LayerSource;

// A stage, open for rendering, and what umbra made of it. Its prims stay
// synced from frame to frame. It holds two frames in progress at most: the one
// that the devices render, and the one that the host syncs ahead.
//
// The render node makes every call on one thread, in this order:
//
// 1. StartFrame syncs frame 0.
// 2. CommitFrame hands frame 0 to the devices, which begin to render it.
// 3. StartFrame syncs frame 1 meanwhile.
// 4. FinishFrame waits until the devices are done with frame 0, and ends it.
// 5. CommitFrame hands over frame 1, and so on.
class Session {
 public:
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  Session(Session&&) = delete;
  Session& operator=(Session&&) = delete;
  // Closes the stage. The destructor catches no exception, because no
  // destructor can report an error
  // (include/umbra/render/frontend/delegate/edge.h).
  ~Session();

  // The figures of the frame finished last: its sync, its commit and each
  // product's render. Empty before the first frame finishes.
  [[nodiscard]] const contract::metric::FrameStatistics& statistics() const
      UMBRA_LIFETIMEBOUND;

  // The figures of loading the stage. A session loads its stage once.
  [[nodiscard]] const contract::metric::LoadStatistics& load_statistics() const
      UMBRA_LIFETIMEBOUND;

  // Starts the run's frame `number`, from 0, at `time_code`, or at the
  // default time for none. The devices draw the frame's samples by its
  // number (include/umbra/contract/product/frame_parameters.h). StartFrame
  // syncs the frame through Hydra. It holds the frame from the devices until
  // CommitFrame hands it to them. Meanwhile the devices may still render the
  // frame before.
  //
  // A frame is in progress from its StartFrame to its FinishFrame, and at
  // most two are. StartFrame fails with kInternal when two are, or when the
  // frame started before is still held. It waits until every device has
  // committed the frame started before, if any.
  //
  // The sync and the commit:
  // - The sync is a phase, a part of the work that umbra times and shows
  //   (include/umbra/base/diagnostic/progress.h). Its name is "Syncing scene"
  //   for the first frame, which adds every prim. It is "Syncing frame
  //   <frame>" for each later one.
  // - The commit is another phase, "Committing scene" or "Committing frame
  //   <frame>", which counts the devices. It begins at the end of the sync,
  //   as the change set is built: the list of what the devices have to add,
  //   update and remove. Each device commits the change set once CommitFrame
  //   hands it over. Once every device has committed, the host copies are
  //   freed.
  // - A later frame gives the devices only the prims that changed since the
  //   last frame, with what changed in each, and the prims removed. Changes
  //   come from the stage's time-varying values and from edits to its prims
  //   between the two frames alike. Edits are made on the thread that calls
  //   StartFrame, between calls.
  // - The stage's units and up axis are read once, at the first frame. The
  //   settings prim is the one that OpenSession chose. Which products it
  //   names, and which vars they name, does not change with time.
  //
  // What a frame commits:
  // - Render settings. They stay on the host, with their camera and their
  //   products. Each product is named after its file, with its frame
  //   expanded. Settings without products render <scene-stem>.<frame>.exr,
  //   with the color.
  // - Render vars. The lpe and primvar render vars are read with their
  //   expression or primvar's name, unchecked, and rendered as 0. The
  //   intrinsic render vars, and the raw ones umbra does not know, are left
  //   out (include/umbra/contract/product/render_vars.h).
  // - Cameras: those the settings and their products see through.
  // - Meshes. Each visible mesh becomes a prototype, held once, and one
  //   instance for each place where the stage puts it
  //   (include/umbra/render/frontend/delegate/instancer.h). An implicit
  //   surface, such as a sphere given by its radius alone, becomes a mesh
  //   first. An instance keeps the primvars, the values on its surface, that
  //   the stage gives it alone. Nested instancers are flattened into one
  //   level.
  // - Motion. What moves is sampled at several times while the shutter of the
  //   settings' camera is open
  //   (include/umbra/render/frontend/delegate/motion_samples.h).
  //   There is none when the settings disable motion blur. The moving
  //   transforms of instances and cameras, and the moving points of meshes,
  //   get equally spaced samples over the shutter. Their count is the
  //   shutter's two ends plus one per authored time within it, at most 16.
  // - Subdivision. A mesh whose subdivisionScheme is catmullClark, loop or
  //   bilinear stands for a smoother surface, its limit surface
  //   (include/umbra/render/frontend/subdivision/subdivision.h). OpenSubdiv
  //   refines the mesh into triangles of that surface. The refinement keeps
  //   its creases, corners, holes and
  //   faceVaryingLinearInterpolation. It stops once the mesh's edges span at
  //   most umbra:dicingRate pixels: a float from the settings, else 1. The
  //   edges are seen from the settings' camera, on the mesh's instance
  //   that looks largest over the shutter. A mesh is refined again at a
  //   frame when that view, its instances or what it is refined from
  //   changed.
  // - Materials. Every Material prim is committed from its first sync to its
  //   removal. It is committed as a material network, a graph of nodes that
  //   ends at the surface
  //   (include/umbra/render/frontend/delegate/material.h). The nodes are
  //   MaterialX nodedefs and .oso shaders. UsdPreviewSurface's nodes become
  //   MaterialX's. OpenColorIO converts the colors into ACEScg from their
  //   color space (include/umbra/base/colorimetry/colorimetry.h).
  // - Textures. Ar, OpenUSD's resolver of file names, finds the absolute file
  //   of each texture. A UDIM set, one texture split over many files, keeps
  //   its <UDIM> token. Each texture keeps its color space. It is committed
  //   once for every material and light that reads it.
  // - Fallbacks. A material that does not translate renders as an 18% gray
  //   diffuse. A mesh without a material renders as its displayColor,
  //   converted into ACEScg, when it has one.
  // - Lights. The visible UsdLux lights (sphere, rect, disk, cylinder,
  //   distant and dome lights) are committed with their shapes in meters,
  //   placed by their instances. Their colors are converted into ACEScg, and
  //   their color temperatures kept as such. Their textures resolve as the
  //   materials' do. A light texture with no color space is sRGB when the
  //   file is, and scene-linear otherwise.
  // - IES profiles. An IES profile says how bright a real lamp is in each
  //   direction (src/render/frontend/delegate/ies_profile.h). It is read into
  //   a table, with its TILT data. The TILT data is in the profile, or in the
  //   file that its TILT line names. It gives each instance a tilt factor,
  //   for the angle at which the instance hangs at the frame
  //   (include/umbra/render/frontend/ies/ies_tilt.h).
  // - Dome lights. A DomeLight_1's orientation follows its poleAxis. For
  //   "scene", the poleAxis is the stage's upAxis.
  // - Mesh lights. A mesh light's mesh is committed with its emission, read
  //   as a light's.
  // - Physical lights. A light has no control that a real lamp lacks
  //   (docs/adr/0010-lights-are-physical.md). The diffuse and specular
  //   multipliers, focus, cone softness, IES angle scale and shadow controls
  //   of lights and mesh lights are not taken.
  //
  // One warning each reports:
  // - the render vars left out, and those rendered as 0;
  // - each camera whose exposure scale is not finite and above 0, rendered at
  //   a scale of 1;
  // - the invalid meshes, dropped;
  // - the curves, points and volumes, left out;
  // - the materials that do not translate;
  // - the textures that do not resolve, rendered with their node's fallback
  //   value;
  // - the materials that connect a displacement or a volume, which is not
  //   rendered;
  // - the lights that link geometry, as every light lights everything;
  // - the geometry and plugin lights, left out;
  // - the PortalLights that no rendered dome light targets, left out;
  // - the dome lights that target a prim that is not a PortalLight;
  // - the lights' filters, ignored;
  // - the lights' IES profiles not read, the lights rendered without them;
  // - the TILT data of IES profiles not read, the lights rendered without
  //   it;
  // - the lights' color temperatures not above 0 K;
  // - the lights' colors that do not convert, rendered white;
  // - the lights' textures not read;
  // - the lights that light no surface, as no device samples them, mesh
  //   lights among them;
  // - the lights that emit their color alone, without their texture;
  // - the lights that spread the mean of their IES profile evenly over their
  //   directions;
  // - each artistic control the lights and the mesh lights author;
  // - the prims whose topology changes within the shutter, rendered without
  //   motion blur;
  // - the prims resampled down to 16 samples.
  //
  // A warning a frame logged is not logged again by a later frame.
  //
  // The render of each product:
  // - Each product renders through a render pass of its own
  //   (include/umbra/render/frontend/delegate/render_pass.h). The render is
  //   a phase, "Rendering <file>". It counts the sample passes rendered over
  //   the product's samples per pixel, and its line ends with the pixels.
  // - A pass is one sample of every pixel of the product's data window. The
  //   data window holds the pixels whose centers lie in the product's
  //   dataWindowNDC.
  // - The passes come from the feed at the product's index among the
  //   LoadOptions' passes. Every device renders them on a host thread of its
  //   own, into a film of its own.
  // - A device film is the image that one device has so far. The devices'
  //   films merge into one partial film, in render buffers of float32, one
  //   per var. The buffers of the lpe and primvar vars stay at 0.
  // - The samples per pixel are umbra:samplesPerPixel, an int from the
  //   product, else from the settings, else 64.
  //
  // Errors:
  // - kNotFound: no RenderSettings prim is at the settings' path.
  // - kInvalidArgument: the settings or a product have no camera, or one
  //   that is not a Camera, or one whose transform cannot be inverted. Or a
  //   product has no orderedVars, or none that umbra renders, or a var named
  //   as umbra names its own layers (IsReservedVarName in
  //   include/umbra/contract/product/render_vars.h), or its file is not .exr.
  //   Or its dataWindowNDC holds no pixel. Or umbra:samplesPerPixel is not an
  //   int above 0. Or the settings' umbra:dicingRate is not a float above 0. Or
  //   a material reads a texture or shader, or a light a texture, inside a
  //   package (.usdz). Or the passes have no feed for a product.
  // - A device's error, naming the device, when its commit or its render
  //   fails.
  // StartFrame fails with the errors of the sync and of the commit's build.
  // FinishFrame fails with the errors of the devices. Any error ends the run:
  // the caller starts no further frame.
  [[nodiscard]] std::expected<void, base::core::Error> StartFrame(
      base::quantity::FrameIndex number,
      std::optional<base::quantity::TimeCode> time_code);

  // Hands the frame started last to the devices. Waits until every device
  // has committed the frame or sat it out. A device sits out when it ran out
  // of memory at a commit, or when it is a GPU that failed as it rendered: it
  // renders nothing more in the run
  // (include/umbra/device/pipeline/frame_render.h). Returns the figures of
  // each device's commit, with whether the device sits out. The figures are
  // empty when a device failed the commit, which FinishFrame then reports.
  // Call it once the frame before, if any, is finished. Fails with kInternal
  // when no frame was started.
  [[nodiscard]] std::expected<contract::metric::CommitStatistics,
                              base::core::Error>
  CommitFrame();

  // Finishes the oldest frame started, on the calling thread. Meanwhile the
  // host may sync the next frame. FinishFrame returns once every device has
  // returned from each of the frame's products, and the passes have taken
  // their last partial films. Then it ends the frame, whose figures
  // statistics() gives. Fails as StartFrame says. Also fails with kInternal
  // when no frame is left to finish, or the frame was never committed.
  [[nodiscard]] std::expected<void, base::core::Error> FinishFrame();

  // Syncs frame `number` at `time_code` as StartFrame does, from nothing: Hydra
  // is built anew, so the change set adds every prim, diced. Each device then
  // estimates it with the frame's products, on the calling thread, and
  // commits nothing (device::pipeline::Device::EstimateMemory). A device's
  // error stays in its entry. Fails as StartFrame does, and with
  // kFailedPrecondition on a session that has passes.
  [[nodiscard]] std::expected<FrameEstimate, base::core::Error> EstimateFrame(
      base::quantity::FrameIndex number,
      std::optional<base::quantity::TimeCode> time_code);

  // The render settings of the frame started last, with their products,
  // once synced. Empty before.
  [[nodiscard]] const delegate::RenderSettings& synced() const
      UMBRA_LIFETIMEBOUND;

  // The bytes of the host copies of the frame started last, by kind, once
  // synced: the frame's changes. Zeros before.
  [[nodiscard]] contract::metric::HostCopyStatistics synced_host_copies() const;

  // The layers of the stage, the files it is made of. The render node digests
  // them into its stage identity, by which the coordinator node checks that
  // every render node renders the same scene. Fails with kInternal when
  // OpenUSD throws reading one.
  [[nodiscard]] std::expected<std::vector<LayerSource>, base::core::Error>
  Layers() const;

  // The session's state, which holds OpenUSD's types.
  // src/render/frontend/session/session.cc defines it, so that no OpenUSD
  // type reaches this header.
  struct State;

  // Takes `state`, whose stage is open. OpenSession builds sessions; this
  // constructor is public only for std::make_unique.
  explicit Session(std::unique_ptr<State> state);

 private:
  // Never null.
  std::unique_ptr<State> state_;
};

// The path of the RenderSettings prim that a name chooses, such as
// "/Render/final". Its error says why the name, or the stage, chooses no
// prim. The user can correct that error.
using ChosenSettings = std::expected<std::string, base::core::Error>;

// Finds the RenderSettings prim named `name` in the USD file at `path`
// (base::bridge::usd::SettingsPathNamed). An empty `name` selects the stage's
// renderSettingsPrimPath. The stage opens without its payloads, so the prims
// in them are not searched. OpenUSD's warnings as it combines the layers are
// logged.
//
// The two levels of the result keep the user's errors apart from the
// scene's. The outer error says the stage cannot be read: it fails as
// OpenSession does. The inner error, of kInvalidArgument, says the user's
// choice chooses no prim:
// - no RenderSettings prim has the name, or several have it;
// - neither the name nor the stage names settings
//   (contract::product::kNoSettingsMessage).
[[nodiscard]] std::expected<ChosenSettings, base::core::Error>
FindRenderSettings(std::string_view path, std::string_view name);

// Reads the render plan of the USD file at `path`, with the RenderSettings
// prim at `settings_path`, as FindRenderSettings gives it. The plan is read
// from the file's layers. Only the payloads that hold the settings and their
// products are loaded. So a caller can check where the render writes before
// anything slow. The plan's settings_path is the path OpenSession then
// takes. OpenUSD's warnings as it combines the layers are logged, and
// OpenSession logs them again.
//
// Fails as OpenSession does. Also fails with kNotFound when no
// RenderSettings prim is at `settings_path`, such as when the stage's
// renderSettingsPrimPath names no prim.
[[nodiscard]] std::expected<RenderPlan, base::core::Error> ReadRenderPlan(
    std::string_view path, std::string_view settings_path);

// The RenderSettings prim at `settings_path` of the USD file at `path`, read
// at each of `time_codes` in order, as the coordinator node reads it
// (include/umbra/base/bridge/usd/render_settings.h). As ReadRenderPlan does,
// it loads only the payloads that hold the settings, their products and their
// vars. So `umbra render --dry-run` checks a crop before anything slow.
//
// Fails as ReadRenderPlan does, and as base::bridge::usd::ReadRenderSettings
// does.
[[nodiscard]] std::expected<std::vector<base::bridge::usd::SettingsPrim>,
                            base::core::Error>
ReadPlannedSettings(
    std::string_view path, std::string_view settings_path,
    std::span<const std::optional<base::quantity::TimeCode>> time_codes);

// Opens a session on the USD file at `path`. Opening is the render's first
// phase, "Loading stage". The phase counts the layers, and its line ends
// with the prims. OpenSession opens the stage with every payload loaded and
// no session layer (include/umbra/base/bridge/usd/stage.h). OpenUSD's warnings
// as it combines the layers, such as a missing sublayer, go to the log. The
// session commits its frames to `devices`, which must outlive it.
//
// Errors:
// - kNotFound: the file does not exist.
// - kInvalidArgument: the file cannot be read, or its stage does not open
//   or compose. Or there are no settings, or the settings' path is not that
//   of a prim.
[[nodiscard]] std::expected<std::unique_ptr<Session>, base::core::Error>
OpenSession(std::string_view path, const LoadOptions& options,
            std::span<device::pipeline::Device* const> devices
                UMBRA_LIFETIMEBOUND);

}  // namespace umbra::render::frontend::session

UMBRA_ASSUME_NONNULL_END
