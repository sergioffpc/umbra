// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The API a render node opens: OpenSession loads a USD stage into a
// Session, which renders it frame by frame on the render node's devices
// through umbra's render delegate, as a Hydra renderer
// (docs/adr/0012-umbra-is-a-hydra-renderer.md,
// docs/adr/0035-only-the-render-node-renders.md). Its diagnostics go to
// umbra's log as the usd component, and no OpenUSD type leaves it, nor any
// exception: each function that reaches OpenUSD catches at its edge what
// OpenUSD throws, and fails with kInternal, naming the library and the
// exception (src/delegate/edge.h); the accessors, which give what the
// session holds, throw nothing.
//
// Each frame runs in two steps: Hydra syncs the stage's prims into host
// copies, and the delegate commits them to every device, which renders from
// its own memory (docs/adr/0013-devices-render-from-their-own-memory.md).
// See src/delegate/hydra.h. A frame then renders each render product, an
// image file holding render vars, one quantity per pixel each; see
// include/umbra/render/render_vars.h. Its products' sample passes come from
// the coordinator, and their films go back to it as partial films
// (include/umbra/device/product_passes.h): the coordinator folds them,
// denoises and writes the files, so the session merges, denoises and
// writes nothing. The frames render one after another: the session syncs
// the next frame on the host while the devices render one, and holds it
// from them until the render node commits it, once its coordinator
// announces it (docs/adr/0036-frames-render-one-after-another.md).

#ifndef UMBRA_DELEGATE_SESSION_H_
#define UMBRA_DELEGATE_SESSION_H_

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/device.h"
#include "umbra/device/product_passes.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/render_product.h"
#include "umbra/render/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate {

// How a stage is loaded.
struct LoadOptions {
  // The path of the RenderSettings prim to render with, or empty for the
  // stage's renderSettingsPrimPath.
  std::string settings;
  // Where the products' sample passes come from, and their partial films
  // go: the render node's, whose coordinator hands the passes out
  // (include/umbra/device/product_passes.h). It outlives the session. The
  // devices of a product swap and zero, and it takes their films as
  // partial films.
  device::ProductPasses* passes;
};

// The time codes a stage's animation spans, both included.
struct TimeCodes {
  // The first, in the stage's time codes; at most end.
  double start = 0.0;
  // The last.
  double end = 0.0;
};

// A render var and a render product as authored, the render module's,
// named here as the render plan gives them.
using render::PlannedProduct;
using render::PlannedVar;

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

// A layer of the stage, as a digest of its contents reads it: the render
// module's, named here as the session gives it
// (include/umbra/render/stage_identity.h).
using render::LayerSource;

// What a render node keeps alive while it renders: the stage, its render
// index and umbra's render delegate, whose prims stay synced from frame to
// frame, and up to two frames in progress. The render node starts a frame
// (StartFrame), which syncs it on the host while the devices render the
// frame before; once that one is finished (FinishFrame), it commits the
// frame on the devices (CommitFrame), starts the next, then finishes the
// frame, and so on.
class Session {
 public:
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  Session(Session&&) = delete;
  Session& operator=(Session&&) = delete;
  ~Session();

  // The render settings of the frame finished last, once one is; empty
  // before.
  [[nodiscard]] const RenderSettings& settings() const UMBRA_LIFETIMEBOUND;

  // The figures of the frame finished last: its sync, its commit and each
  // product's render; empty before.
  [[nodiscard]] const render::FrameStatistics& statistics() const
      UMBRA_LIFETIMEBOUND;

  // The figures of loading the stage, once per session.
  [[nodiscard]] const render::LoadStatistics& load_statistics() const
      UMBRA_LIFETIMEBOUND;

  // Starts the stage at `frame`, or at the default time for none: syncs it
  // through Hydra and holds it from the devices, which may still render the
  // frame before, until CommitFrame hands it to them. At most two frames
  // are in progress, from their StartFrame to their FinishFrame: with two,
  // or with the frame started before still held, it fails with kInternal.
  // It first waits until every device has committed the frame started
  // before, if any.
  //
  // Hydra syncs the stage into the host copies of the delegate's prims, as
  // a phase of the render: "Syncing scene" for the first frame, which adds
  // every prim, and "Syncing frame <frame>" for each later one. Then each
  // device commits them as CommitFrame hands them, and once every device
  // has they are freed, as a phase of its own, "Committing scene" or
  // "Committing frame <frame>", which counts the devices. A later frame
  // gives the devices only the prims that changed since the last, with what
  // changed in each, and the prims removed, the stage's time-varying values
  // and the edits made to its prims between the two frames alike. Such
  // edits are made on the thread that calls StartFrame, between calls. The
  // stage's metadata (its units and up axis) and the render plan OpenSession
  // read (the settings prim, its products and their vars) stay as the
  // session opened them. The stage, its textures and what does not change
  // are loaded once. A frame commits the render settings, which stay on the
  // host, their camera and their products, each named after its file, its
  // frame expanded; settings without products render
  // <scene-stem>.<frame>.exr, with the color. The lpe and primvar render vars
  // are read with their expression or primvar's name, unchecked; the
  // intrinsic ones and the raw ones umbra does not know are left out, with
  // one warning. The cameras committed are those the settings and their
  // products see through.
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
  // dataWindowNDC, and whose line ends with the pixels: its passes come from
  // the feed of its index among the LoadOptions' passes, every device renders
  // them on a host thread of its own into a film of its own, and the films
  // go as partial films, merged into render buffers of float32, one per
  // var, those of the lpe and primvar vars left at 0. A product with a
  // denoised var, a raw var whose sourceName is "denoised", renders its
  // color, albedo and normal, into render buffers of their own for those it
  // has no var of, which its partial films carry for the coordinator to
  // denoise from. Its samples per pixel are umbra:samplesPerPixel, an int
  // from the product, else from the settings, else 64.
  //
  // Fails with kNotFound when no RenderSettings prim is at the settings'
  // path; kInvalidArgument when the settings or a product have no camera or
  // one that is not a Camera, a product has no orderedVars or its file is
  // not .exr, its dataWindowNDC holds no pixel or umbra:samplesPerPixel is
  // not an int above 0, the settings' umbra:dicingRate is not a float
  // above 0, a material reads a texture or shader, or a light a texture,
  // inside a package (.usdz), or the passes have no feed for a product; and
  // with a device's error, naming the device, when its commit or its render
  // fails. The session renders no further frame then. StartFrame fails with
  // the errors of the sync and the commit's build; FinishFrame with the
  // others.
  [[nodiscard]] std::expected<void, core::Error> StartFrame(
      std::optional<double> frame);

  // Hands the frame started last to the devices, and waits until every
  // device has committed it or sat it out; gives the commit's figures, each
  // device's with whether the frame fit it, or none when a device failed
  // it, as FinishFrame then reports. Call it once the frame before, if any,
  // is finished. Fails with kInternal when no frame was started.
  [[nodiscard]] std::expected<render::CommitStatistics, core::Error>
  CommitFrame();

  // Finishes the oldest frame started, on the calling thread, while the
  // host may sync the next one: returns once every device has returned
  // from each of its products, their last partial films taken by the
  // passes, and ends it, which then gives settings() and statistics().
  // Fails as StartFrame says, and with kInternal when no frame is left to
  // finish or it was never committed.
  [[nodiscard]] std::expected<void, core::Error> FinishFrame();

  // The render settings of the frame started last, once synced, with its
  // products; empty before.
  [[nodiscard]] const RenderSettings& synced() const UMBRA_LIFETIMEBOUND;

  // The layers of the stage, as the identity of a render node's stage
  // digests them. Fails with kInternal when OpenUSD throws reading one.
  [[nodiscard]] std::expected<std::vector<LayerSource>, core::Error> Layers()
      const;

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

// Reads the plan of a render of the USD file at `path` with the
// RenderSettings prim at `settings`, or the stage's for empty, from its
// layers, loading only the payloads that hold the settings and their
// products, so that a caller can check where the render writes before
// anything slow. The RenderSettings prim is chosen as OpenSession chooses
// it. Its composition warnings are logged, as OpenSession logs them again.
//
// Fails as OpenSession does, and with kNotFound when no RenderSettings
// prim is at the settings' path.
[[nodiscard]] std::expected<RenderPlan, core::Error> ReadRenderPlan(
    std::string_view path, std::string_view settings);

// Opens a session on the USD file at `path`, as the render's first phase,
// "Loading stage", which counts the layers and whose line ends with the
// prims: opens its stage, with every payload loaded and no
// session layer; warnings while composing (a missing sublayer) go to the
// log. Its frames are committed to `devices`, which must outlive the
// session.
//
// Fails with kNotFound when the file does not exist, and kInvalidArgument
// when the file cannot be read or its stage does not open or compose, there
// are no settings, or the settings' path is not that of a prim.
[[nodiscard]] std::expected<std::unique_ptr<Session>, core::Error> OpenSession(
    std::string_view path, const LoadOptions& options,
    std::span<device::Device* const> devices UMBRA_LIFETIMEBOUND);

}  // namespace umbra::delegate

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_SESSION_H_
