// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The API a render node opens. OpenSession loads a USD stage into a
// Session. The session renders the stage frame by frame on the render node's
// devices, through umbra's render delegate, as a Hydra renderer
// (docs/adr/0012-umbra-is-a-hydra-renderer.md,
// docs/adr/0035-only-the-render-node-renders.md). Its diagnostics go to
// umbra's log as the usd component. No OpenUSD type and no exception leaves
// it: what OpenUSD throws fails a function with kInternal
// (include/umbra/render/frontend/delegate/edge.h).
//
// Each frame runs in two steps. Hydra syncs the stage's prims into host
// copies. Then the render delegate commits the host copies to every device,
// which renders from its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). See
// include/umbra/render/frontend/delegate/hydra.h.
//
// A frame then renders each render product. A render product is an image
// file that holds render vars, each one quantity per pixel (see
// include/umbra/contract/product/render_vars.h). The coordinator node hands out
// the products' sample passes. The films go back to it as partial films
// (include/umbra/contract/pass/product_passes.h). The coordinator node folds
// them, denoises and writes the files. So the session merges, denoises and
// writes nothing.
//
// The frames render one after another. The session syncs the next frame on
// the host while the devices render one. It holds the next frame from the
// devices until the render node commits it. The render node commits it once
// its coordinator node announces it
// (docs/adr/0036-frames-render-one-after-another.md).

#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/frontend/delegate/render_settings.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

// How OpenSession loads a stage.
struct LoadOptions {
  // The path of the RenderSettings prim to render with. Empty selects the
  // stage's renderSettingsPrimPath.
  std::string settings;
  // Where the products' sample passes come from, and where their partial
  // films go (include/umbra/contract/pass/product_passes.h). The render node
  // owns the passes, and its coordinator node hands them out. The passes
  // outlive the session. The devices of a product hand their films over by swap
  // and zero, and the passes take those films as partial films.
  contract::pass::ProductPasses* passes;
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

// What a stage renders, as read before the stage is loaded. The plan says
// where the files go, and whether each frame gets files of its own.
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

// What a render node keeps alive while it renders. The session holds the
// stage, its render index and umbra's render delegate, whose prims stay
// synced from frame to frame. It holds up to two frames in progress. The
// render node drives it in this order:
// 1. StartFrame syncs a frame on the host, while the devices render the
//    frame before.
// 2. FinishFrame finishes the frame before.
// 3. CommitFrame commits the new frame on the devices.
// 4. StartFrame starts the next frame, then FinishFrame finishes the new
//    one, and so on.
class Session {
 public:
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  Session(Session&&) = delete;
  Session& operator=(Session&&) = delete;
  // Closes the stage and destroys its render index. The destructor catches
  // nothing, as no destructor can report an error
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
  // At most two frames are in progress, from their StartFrame to their
  // FinishFrame. StartFrame fails with kInternal when two are, or when the
  // frame started before is still held. It first waits until every device
  // has committed the frame started before, if any.
  //
  // The sync and the commit:
  // - Hydra syncs the stage into the host copies of the render delegate's
  //   prims. The sync is a phase of the render: "Syncing scene" for the first
  //   frame, which adds every prim, and "Syncing frame <frame>" for each
  //   later one.
  // - Each device commits the host copies as CommitFrame hands them. The
  //   commit is a phase of its own, "Committing scene" or "Committing frame
  //   <frame>", which counts the devices. Once every device has committed,
  //   the host copies are freed.
  // - A later frame gives the devices only the prims that changed since the
  //   last frame, with what changed in each, and the prims removed. Changes
  //   come from the stage's time-varying values and from edits to its prims
  //   between the two frames alike. Edits are made on the thread that calls
  //   StartFrame, between calls.
  // - The stage's metadata (its units and up axis) stays as the session
  //   opened it. So does the render plan OpenSession read: the settings
  //   prim, its products and their vars.
  // - The stage, its textures and what does not change are loaded once.
  //
  // What a frame commits:
  // - Render settings. They stay on the host, with their camera and their
  //   products. Each product is named after its file, with its frame
  //   expanded. Settings without products render <scene-stem>.<frame>.exr,
  //   with the color.
  // - Render vars. The lpe and primvar render vars are read with their
  //   expression or primvar's name, unchecked. The intrinsic render vars,
  //   and the raw ones umbra does not know, are left out with one warning.
  // - Cameras: those the settings and their products see through.
  // - Meshes. The visible meshes, implicit surfaces among them, become
  //   prototypes, each held once, with their instances. A mesh not instanced
  //   has one instance. Native instancing and PointInstancers give one
  //   instance per instance, with the primvars they give per instance.
  //   Nested instancers are flattened into one level.
  // - Motion. Motion is sampled within the shutter of the settings' camera.
  //   There is none when the settings disable motion blur. The moving
  //   transforms of instances and cameras, and the moving points of meshes,
  //   get equally spaced samples over the shutter. Their count is the
  //   shutter's two ends plus one per authored time within it, at most 16.
  // - Subdivision. A mesh whose subdivisionScheme is catmullClark, loop or
  //   bilinear is refined through OpenSubdiv into triangles of its limit
  //   surface. The refinement keeps its creases, corners, holes and
  //   faceVaryingLinearInterpolation. It stops once the mesh's edges span at
  //   most umbra:dicingRate pixels: a float from the settings, else 1. The
  //   edges are seen from the settings' camera, on the mesh's instance
  //   closest to the camera over the shutter. A mesh is refined again at a
  //   frame when that view, its instances or what it is refined from
  //   changed.
  // - Materials. Every Material prim is committed from its first sync to its
  //   removal. It is committed as a neutral network of its surface, of
  //   MaterialX nodedefs and .oso shaders. UsdPreviewSurface's nodes become
  //   MaterialX's. OpenColorIO converts the colors into ACEScg from their
  //   color space. Ar resolves the textures to absolute files, and a UDIM set
  //   keeps its <UDIM> token. Each texture keeps its color space. It is
  //   committed once for every material and light that reads it.
  // - Fallbacks. A material that does not translate renders as an 18% gray
  //   diffuse. A mesh without a material renders as its displayColor,
  //   converted into ACEScg, when it has one.
  // - Lights. The visible UsdLux lights (sphere, rect, disk, cylinder,
  //   distant and dome lights) are committed with their shapes in meters,
  //   placed by their instances. Their colors are converted into ACEScg, and
  //   their color temperatures kept as such. Their textures resolve as the
  //   materials' do. A light texture with no color space is sRGB when the
  //   file is, and scene-linear otherwise.
  // - IES profiles. A light's IES profile is read into a candela table, with
  //   its TILT data. The TILT data is in the profile or in the file its TILT
  //   line names. It gives each instance a tilt factor at its inclination at
  //   the frame.
  // - Dome lights. A DomeLight_1's orientation follows its poleAxis. For
  //   "scene", the poleAxis is the stage's upAxis.
  // - Mesh lights. A mesh light's mesh is committed with its emission, read
  //   as a light's.
  // - Physical lights. Lights and mesh lights are physical. Their diffuse
  //   and specular multipliers, focus, cone softness, IES angle scale and
  //   shadow controls are not taken.
  //
  // One warning each reports:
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
  // - each artistic control the lights and the mesh lights author;
  // - the prims whose topology changes within the shutter, rendered without
  //   motion blur;
  // - the prims resampled down to 16 samples.
  //
  // A warning a frame logged is not logged again by a later frame.
  //
  // The render of each product:
  // - Each product renders through a render pass of its own. The render is
  //   a phase, "Rendering <file>". It counts the sample passes rendered over
  //   the product's samples per pixel, and its line ends with the pixels.
  // - A pass is one sample of every pixel of the product's data window. The
  //   data window holds the pixels whose centers lie in the product's
  //   dataWindowNDC.
  // - The passes come from the feed at the product's index among the
  //   LoadOptions' passes. Every device renders them on a host thread of its
  //   own, into a film of its own.
  // - The films go as partial films. They merge into render buffers of
  //   float32, one per var. The buffers of the lpe and primvar vars stay
  //   at 0.
  // - A denoised var is a raw var whose sourceName is "denoised". A product
  //   with one renders its color, albedo and normal. Those it has no var of
  //   go into render buffers of their own. Its partial films carry them for
  //   the coordinator node to denoise from.
  // - The samples per pixel are umbra:samplesPerPixel, an int from the
  //   product, else from the settings, else 64.
  //
  // Errors:
  // - kNotFound: no RenderSettings prim is at the settings' path.
  // - kInvalidArgument: the settings or a product have no camera, or one
  //   that is not a Camera. Or a product has no orderedVars, or its file is
  //   not .exr. Or its dataWindowNDC holds no pixel. Or umbra:samplesPerPixel
  //   is not an int above 0. Or the settings' umbra:dicingRate is not a
  //   float above 0. Or a material reads a texture or shader, or a light a
  //   texture, inside a package (.usdz). Or the passes have no feed for a
  //   product.
  // - A device's error, naming the device, when its commit or its render
  //   fails.
  // After an error, the session renders no further frame. StartFrame fails
  // with the errors of the sync and of the commit's build. FinishFrame fails
  // with the others.
  [[nodiscard]] std::expected<void, base::core::Error> StartFrame(
      base::quantity::FrameIndex number,
      std::optional<base::quantity::TimeCode> time_code);

  // Hands the frame started last to the devices. Waits until every device
  // has committed the frame or sat it out. Returns the commit's figures:
  // each device's, with whether the frame fit it. The figures are empty when
  // a device failed the commit, which FinishFrame then reports. Call it once
  // the frame before, if any, is finished. Fails with kInternal when no
  // frame was started.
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

  // The render settings of the frame started last, with their products,
  // once synced. Empty before.
  [[nodiscard]] const delegate::RenderSettings& synced() const
      UMBRA_LIFETIMEBOUND;

  // The layers of the stage, as the stage identity of a render node digests
  // them. Fails with kInternal when OpenUSD throws reading one.
  [[nodiscard]] std::expected<std::vector<LayerSource>, base::core::Error>
  Layers() const;

  // The session's state, with OpenUSD's types. It is the render delegate's
  // own. src/render/frontend/session/session.cc defines it, so that no OpenUSD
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
// (base::bridge::usd::SettingsPathNamed). Empty `name` selects the stage's
// renderSettingsPrimPath. The search reads the file's layers. The prims of
// its payloads are not searched. The composition warnings are logged.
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
// takes. The composition warnings are logged, and OpenSession logs them
// again.
//
// Fails as OpenSession does. Also fails with kNotFound when no
// RenderSettings prim is at `settings_path`, such as when the stage's
// renderSettingsPrimPath names no prim.
[[nodiscard]] std::expected<RenderPlan, base::core::Error> ReadRenderPlan(
    std::string_view path, std::string_view settings_path);

// Opens a session on the USD file at `path`. Opening is the render's first
// phase, "Loading stage". The phase counts the layers, and its line ends
// with the prims. OpenSession opens the stage with every payload loaded and
// no session layer. Warnings while composing, such as a missing sublayer,
// go to the log. The session commits its frames to `devices`, which must
// outlive it.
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
