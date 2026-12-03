// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The API a render opens: OpenSession loads a USD stage into a Session,
// which renders it frame by frame on the devices through umbra's render
// delegate, as a Hydra renderer (docs/adr/0012-umbra-is-a-hydra-renderer.md),
// and Display shows the render products while they render. Its diagnostics
// go to umbra's log as the usd component, and no OpenUSD type leaves it.
//
// Each frame runs in two steps: Hydra syncs the stage's prims into host
// copies, and the delegate commits them to every device, which renders from
// its own memory (docs/adr/0013-devices-render-from-their-own-memory.md).
// See src/delegate/hydra.h. A frame then renders each render product, an
// image file holding render vars, one quantity per pixel each; see
// include/umbra/render/render_vars.h. Two frames overlap: the session syncs the
// next frame while the devices render one, and each device commits the next
// frame, and starts it, as it finds no pass left in the one before
// (docs/adr/0027-devices-run-one-frame-ahead.md); a render node's session
// holds the next frame from its devices until its coordinator announces it
// (FrameCommit::kWhenAsked, docs/adr/0036-frames-render-one-after-another.md).

#ifndef UMBRA_DELEGATE_SESSION_H_
#define UMBRA_DELEGATE_SESSION_H_

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/device.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/product_passes.h"
#include "umbra/render/denoiser.h"
#include "umbra/render/display.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/hints.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate {

// When a frame a session starts goes to the devices.
enum class FrameCommit : std::uint8_t {
  // As soon as it is synced: each device commits it, and starts it, as it
  // finds no pass left in the frame before, as a local render does.
  kOnceSynced,
  // Only once asked (Session::CommitFrame): the session syncs the frame on
  // the host while the devices render the one before, and a render node
  // commits it once its coordinator announces it.
  kWhenAsked,
};

// How a stage is loaded.
struct LoadOptions {
  // The path of the RenderSettings prim to render with, or empty for the
  // stage's renderSettingsPrimPath.
  std::string settings;
  // The directory a product's relative productName is resolved against,
  // or empty for the current directory. An absolute productName is
  // written where it says.
  std::string directory;
  // Where the products' sample passes come from, and their partial films
  // go, when another machine hands the passes out, as a render node's do
  // (include/umbra/device/product_passes.h); null for a local render, whose
  // products take their passes from counters of their own. It outlives the
  // session. With it, a product is neither denoised nor checked to have
  // rendered every pass: its devices swap and zero, and it takes their
  // films as partial films instead.
  device::ProductPasses* UMBRA_NULLABLE passes = nullptr;
  // When each frame started goes to the devices.
  FrameCommit commit = FrameCommit::kOnceSynced;
};

// The time codes a stage's animation spans, both included.
struct TimeCodes {
  // The first, in the stage's time codes; at most end.
  double start = 0.0;
  // The last.
  double end = 0.0;
};

// A render var as authored, before the render converts it.
struct PlannedVar {
  // The RenderVar prim's name, its layer's name in the product's file.
  std::string name;
  // What it holds, from its sourceType and sourceName; none for a var
  // umbra leaves out.
  std::optional<RenderVarSource> source;
};

// A render product as authored, before the render converts it.
struct PlannedProduct {
  // The RenderProduct prim's path ("/Render/beauty").
  std::string path;
  // Its productName, its frame tokens unexpanded (see ExpandFrame in
  // include/umbra/render/outputs.h); empty when unauthored.
  std::string name;
  // Its orderedVars, in their order.
  std::vector<PlannedVar> vars;
};

// What a stage renders, as read before it is loaded: where its files go
// and whether its frames get files of their own.
struct RenderPlan {
  // The name of the RenderSettings prim the render uses, the last element
  // of its path: "final" for /Render/final.
  std::string settings;
  // Its path: "/Render/final".
  std::string settings_path;
  // The products of the settings, in their order. Empty for settings
  // without products, whose implicit product's file always holds the frame.
  std::vector<PlannedProduct> products;
  // The stage's startTimeCode and endTimeCode: the one it authors for both
  // when it authors only one, and none when it authors neither.
  std::optional<TimeCodes> time_codes;
};

// A product rendered and its vars' pixels, the render module's types, named
// here as the session gives them.
using render::RenderedProduct;
using render::RenderedVar;

// What shows the products while they render, the render module's, named
// here as the session takes it.
using render::Display;

// A layer of the stage, as a digest of its contents reads it.
struct LayerSource {
  // Its identifier: its path, or an anonymous layer's tag.
  std::string identifier;
  // The file that holds it; empty when no regular file does, as for an
  // anonymous layer or one inside a package.
  std::string file;
  // Its text, when no file holds it; empty otherwise.
  std::string text;
};

// What a render keeps alive while it renders: the stage, its render index
// and umbra's render delegate, whose prims stay synced from frame to frame,
// and up to two frames in progress. A render starts a frame (StartFrame),
// starts the next one while the devices render it, then finishes the first
// (FinishFrame), writes its products and ends it (EndFrame), and so on: at
// most two frames are started and not finished, the next frame starting
// only once the oldest has ended.
class Session {
 public:
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  Session(Session&&) = delete;
  Session& operator=(Session&&) = delete;
  ~Session();

  // The render settings and the frame parameters of the frame finished
  // last, once one is; empty before.
  [[nodiscard]] const RenderSettings& settings() const UMBRA_LIFETIMEBOUND;
  [[nodiscard]] const device::FrameParameters& frame() const
      UMBRA_LIFETIMEBOUND;

  // The stage's timeCodesPerSecond: how many of its time codes make a
  // second, which maps its frames, and their shutters, to seconds. USD
  // falls back to the stage's framesPerSecond when it is not authored, and
  // to 24 when neither is.
  [[nodiscard]] double time_codes_per_second() const;

  // The figures of the frame finished last: its sync, its commit and each
  // product's render, merge and denoise, kept as each phase ends. The
  // caller that writes the products keeps each product's write in it, then
  // calls EndFrame.
  [[nodiscard]] render::FrameStatistics& statistics() UMBRA_LIFETIMEBOUND;
  [[nodiscard]] const render::FrameStatistics& statistics() const
      UMBRA_LIFETIMEBOUND;

  // The figures of loading the stage, once per session.
  [[nodiscard]] const render::LoadStatistics& load_statistics() const
      UMBRA_LIFETIMEBOUND;

  // Ends the frame finished last, once its products are written: reads the
  // host's peak RSS, the frame's whole time, from the start of its
  // StartFrame, and its end, from the start of loading the stage, into its
  // statistics, and logs its summary at info, the time of each phase with a
  // line summed over its products and the peak RSS. Then
  // evaluates the rules of include/umbra/render/hints.h on its figures
  // and the system's since its StartFrame, into hints(). The frame is then
  // no longer in progress: its render buffers go, and Rendered is empty
  // until the next frame is finished, while settings(), frame() and
  // statistics() keep its own. A third frame may start only once the
  // oldest has ended.
  void EndFrame();

  // The hints the frame ended last fired, for its line of the report; empty
  // before the first EndFrame and on a healthy machine.
  [[nodiscard]] const std::vector<render::Hint>& hints() const
      UMBRA_LIFETIMEBOUND;

  // Ends the render, after its last EndFrame: for more than one frame
  // ended, logs its summary at info: its whole time, from the start of
  // loading the stage, the load's time, each other phase's mean per frame,
  // and the peak RSS; nothing for a single frame. Then logs at info each
  // finding the frames fired, once, as the first frame to fire it measured
  // it (include/umbra/render/hints.h).
  void EndRender() const;

  // The products of the frame finished last, with their pixels, valid until
  // it ends (EndFrame); empty once it has.
  [[nodiscard]] std::vector<RenderedProduct> Rendered() const
      UMBRA_LIFETIMEBOUND;

  // Starts the stage at `frame`, or at the default time for none: syncs it
  // through Hydra and hands it to the devices, which commit it, then render
  // each of its products, once each has found no pass left in the frame
  // before, if any; returns while they render. At most two frames are in
  // progress, from their StartFrame to their EndFrame: with two, it fails
  // with kInternal, and the next frame waits until the oldest has ended.
  // It first waits until every device has committed the frame started
  // before, if any.
  //
  // Hydra syncs the stage into the host copies of the delegate's prims, as
  // a phase of the render: "Syncing scene" for the first frame, which adds
  // every prim, and "Syncing frame <frame>" for each later one. Then each
  // device commits them as it moves to the frame, and once every device has
  // they are freed, as a phase of its own, "Committing scene" or "Committing
  // frame <frame>", which counts the devices, and whose line shows only once
  // it is done while another frame is in progress. A later frame gives the
  // devices only the prims that changed since the last, with what changed in
  // each, and the prims removed, the stage's time-varying values and the
  // edits made to its prims between the two frames alike. Such edits are
  // made on the thread that calls StartFrame, between calls. The stage's
  // metadata (its units and up axis) and the render plan OpenSession read
  // (the settings prim, its products and their vars) stay as the session
  // opened them. The
  // stage, its textures and what does not change are loaded once. A frame
  // commits the render settings, which stay on the host, their camera and their
  // products, whose files, resolved against the directory of the session's
  // LoadOptions unless absolute, are checked writable, their missing
  // directories created. Settings without products write
  // <scene-stem>.<frame>.exr there, with the color. The lpe and primvar render
  // vars are read with their expression or primvar's name, unchecked; the
  // intrinsic ones and the raw ones umbra does not know are left out, with one
  // warning. The cameras committed are those the settings and their products
  // see through.
  // The visible meshes, implicit surfaces among them, become prototypes, held
  // once, with their instances: one for a mesh not instanced, and one for
  // each instance of native instancing and PointInstancers, nested
  // instancers flattened into one level, with the primvars they give per
  // instance. Motion is sampled within the shutter of the settings' camera,
  // none when the settings disable motion blur: the transforms of the
  // instances and cameras, and the points of the meshes, that move get
  // equally spaced samples over it, as many as they have within it, at least
  // 2 and at most 16. A mesh whose subdivisionScheme is catmullClark,
  // loop or bilinear is refined through OpenSubdiv into triangles of its
  // limit surface, with its creases, corners, holes and
  // faceVaryingLinearInterpolation, until its edges span at most
  // umbra:dicingRate pixels, a float from the settings, else 1, seen from
  // the settings' camera on its instance closest to it over the shutter.
  // It is refined again at a frame when that view, its instances or what it
  // is refined from changed. Every Material prim is committed, from its first
  // sync to its removal, as a neutral network of its surface, of MaterialX
  // nodedefs (UsdPreviewSurface's nodes as MaterialX's) and .oso shaders,
  // their colors converted into ACEScg through OpenColorIO from their color
  // space, and their textures resolved by Ar to absolute files, a UDIM set
  // keeping its <UDIM> token, each with its color space, and committed once
  // for every material and light that reads it. A material that does
  // not translate is rendered as an 18% gray diffuse; a mesh without one, as
  // its displayColor, converted into ACEScg, when it has one. The visible
  // UsdLux lights (sphere, rect, disk, cylinder, distant and dome lights)
  // are committed with their shapes in meters, placed by their instances, their
  // colors converted into ACEScg, their color temperatures kept as such, and
  // their textures resolved as the materials' are, those with no color space
  // sRGB when the file is and scene-linear otherwise, and their IES profiles
  // read into candela tables, with their TILT data, included or in the file
  // their TILT line names, which gives each instance a tilt factor at its
  // inclination at the frame; a DomeLight_1's orientation follows its
  // poleAxis, the stage's upAxis for "scene". A mesh light's mesh is
  // committed with its emission, read as a light's. Lights and mesh lights
  // are physical: their diffuse and specular multipliers, focus, cone
  // softness, IES angle scale and shadow controls are not taken. One warning
  // each reports the invalid meshes, dropped, the curves, points and volumes,
  // left out, the materials that do not translate, the textures that do not
  // resolve, rendered with their node's fallback value, the materials that
  // connect a displacement or a volume, not rendered, the lights that link
  // geometry (every light lights everything), the geometry and plugin lights,
  // left out, the PortalLights no rendered dome light targets, left out, the
  // dome lights that target a prim that is not a PortalLight, the lights'
  // filters, ignored, their IES profiles not read, rendered without them, the
  // TILT data of their IES profiles not read, rendered without it, their color
  // temperatures not above 0 K, their colors that do not convert, rendered
  // white, their textures not read, each artistic control the lights and the
  // mesh lights author, the prims whose topology changes within the shutter,
  // rendered without motion blur, and those resampled down to 16 samples.
  //
  // A warning a frame logged is not logged again by a later one.
  //
  // Each product then renders through a render pass of its own, as a phase
  // of the render, "Rendering <file>", which counts the sample passes
  // rendered over its samples per pixel, each pass one sample of every
  // pixel of its data window, the pixels whose centers lie in its
  // dataWindowNDC, and whose line ends with the pixels: every device renders
  // passes on a host thread of its own into a film of its own, and the films
  // are merged, timed with no line, into render buffers of float32, one per
  // var, those of the lpe and primvar vars left at 0. Its
  // samples per pixel are umbra:samplesPerPixel, an int from the product,
  // else from the settings, else 64. A product with a denoised var, a raw
  // var whose sourceName is "denoised", renders its color, albedo and
  // normal, into render buffers of their own for those it has no var of,
  // which no file holds; once rendered, its color is denoised from them
  // through Open Image Denoise, on the whole image, into the denoised
  // var, RGBA with the color's alpha, as a phase of its own,
  // "Denoising <file>", which counts its pixels. The denoiser is created
  // once, for the first product that has such a var, and serves every
  // later product and frame.
  //
  // Fails with kNotFound when no RenderSettings prim is at the settings'
  // path; kInvalidArgument when the settings or a product have no camera or
  // one that is not a Camera, a product has no orderedVars or its file is
  // not .exr, its dataWindowNDC holds no pixel or umbra:samplesPerPixel is
  // not an int above 0, the settings' umbra:dicingRate is not a float
  // above 0, or a material reads a texture or shader, or a light
  // a texture, inside a package (.usdz); kUnavailable when a product's file
  // cannot be written, or no device takes the passes of a product; with a
  // device's error, naming the device, when its commit or its render fails;
  // and with Open Image Denoise's error, naming the product's file, when a
  // denoise fails.
  // The session renders no further frame then. StartFrame fails with the
  // errors of the sync and the commit's build; FinishFrame with the others.
  //
  // With FrameCommit::kWhenAsked, the frame is synced and its products
  // prepared, but the devices commit it only once CommitFrame hands it to
  // them; the frame before keeps rendering meanwhile.
  //
  // With a run control (SetRunControl), a run asked to stop starts nothing
  // more: a frame started once it was asked syncs nothing.
  [[nodiscard]] std::expected<void, core::Error> StartFrame(
      std::optional<double> frame);

  // Finishes the oldest frame started, on the calling thread, while the
  // devices render the next one, if started: merges and denoises each of
  // its products once every device has returned from it, as the phases of
  // StartFrame say, and makes it the frame finished last, whose products and
  // figures the caller reads, then writes, before EndFrame. Gives kStopped
  // when the run was asked to stop before the frame synced, or before every
  // product rendered whole: the products rendering have stopped, their
  // devices having finished their batches, without denoising them nor
  // starting the products after them. Its products must not be written: the
  // progress (Checkpoint) holds what it rendered. A frame stopped, or one
  // that fails, finishes the frame started after it too, which then holds
  // what it rendered. Fails as StartFrame says.
  [[nodiscard]] std::expected<FrameEnd, core::Error> FinishFrame();

  // Hands the frame started last to the devices, if the session holds it
  // (FrameCommit::kWhenAsked), and waits until every device has committed
  // it or sat it out, as AwaitCommitted does; gives the commit's figures,
  // each device's with whether the frame fit it, or none when a device
  // failed it, as FinishFrame then reports. Call it once the frame before,
  // if any, is finished. Fails with kInternal when no frame was started.
  [[nodiscard]] std::expected<render::CommitStatistics, core::Error>
  CommitFrame();

  // The render settings of the frame started last, once synced, with its
  // products; empty before.
  [[nodiscard]] const RenderSettings& synced() const UMBRA_LIFETIMEBOUND;

  // Waits until every device has committed the frame started last, or
  // never will, as a device that fails does: then FinishFrame fails.
  // Returns at once with no frame in progress. Fails with kInternal when
  // no frame was started.
  [[nodiscard]] std::expected<void, core::Error> AwaitCommitted();

  // The checkpoint of the run whose oldest frame not written is `frame`
  // (include/umbra/delegate/checkpoint.h): each frame in progress, up to
  // two, the oldest first, with its products rendered with the passes
  // their render buffers hold, each product rendering with those its
  // devices' films hold, which it asks the devices to copy and waits for,
  // until `stop`, and the others with none; with no frame in progress,
  // `frame` alone, with every product of the frame before, with none. The
  // products' files are known only once their frame has started. Each
  // frame holds the size and modification time of the textures the devices
  // hold. Empty before the first frame has started. Callable from any
  // thread while the session renders, but not while it is destroyed.
  [[nodiscard]] std::vector<CheckpointFrame> Checkpoint(
      std::optional<double> frame, const std::stop_token& stop);

  // Has the render of each frame of `resumed`, the frames in progress of
  // the checkpoint a run resumes from
  // (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md), take it up: each
  // of its products starts from the films of the checkpoint's product of the
  // same index, renders only the passes they do not hold, and merges them
  // with its devices' films; a product the checkpoint holds whole renders
  // no pass. A product that is not the checkpoint's, by its file, samples
  // per pixel, data window or vars, fails that frame's render with
  // kInvalidArgument. Applies to the next render of each frame alone.
  void Resume(std::vector<CheckpointFrame> resumed);

  // Has `control`, which outlives the session, ask its run to stop
  // (include/umbra/delegate/checkpoint.h), from the next frame on.
  void SetRunControl(const RunControl& control UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // The layers of the stage, as the checkpoint's identity of the run
  // digests them.
  [[nodiscard]] std::vector<LayerSource> Layers() const;

  // Its state, with OpenUSD's types: the delegate's own, defined in
  // src/delegate/session.cc so that no OpenUSD type reaches this header.
  struct State;

  // Takes `state`, whose stage is open; OpenSession is the way to build
  // one, and this is public only for std::make_unique.
  explicit Session(std::unique_ptr<State> state);

 private:
  // Never null.
  std::unique_ptr<State> state_;
};

// Reads the plan of a render of the USD file at `path` with `options`
// from its layers, loading only the payloads that hold the settings and
// their products, so that a caller can check where the render writes
// before anything slow. The RenderSettings
// prim is chosen as OpenSession chooses it. Its composition warnings are
// logged, as OpenSession logs them again.
//
// Fails as OpenSession does, and with kNotFound when no RenderSettings
// prim is at the settings' path.
[[nodiscard]] std::expected<RenderPlan, core::Error> ReadRenderPlan(
    std::string_view path, const LoadOptions& options);

// Opens a session on the USD file at `path`, as the render's first phase,
// "Loading stage", which counts the layers and whose line ends with the
// prims: opens its stage, with every payload loaded and no
// session layer; warnings while composing (a missing sublayer) go to the
// log. Its frames are committed to `devices`, which must outlive the
// session, its products' denoised vars denoised on the GPU of `gpus`,
// the GPUs among `devices`, of the lowest CUDA ordinal, else on the CPU,
// and its products shown on `display`, if any, which must outlive it too.
// Its products' relative files are written in `options.directory`.
//
// Fails with kNotFound when the file does not exist, and kInvalidArgument
// when the file cannot be read or its stage does not open or compose, there
// are no settings, or the settings' path is not that of a prim.
[[nodiscard]] std::expected<std::unique_ptr<Session>, core::Error> OpenSession(
    std::string_view path, const LoadOptions& options,
    std::span<device::Device* const> devices UMBRA_LIFETIMEBOUND,
    std::span<const render::Gpu> gpus,
    Display* UMBRA_NULLABLE display UMBRA_LIFETIMEBOUND = nullptr);

}  // namespace umbra::delegate

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_SESSION_H_
