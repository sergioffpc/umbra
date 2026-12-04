// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's render pass and render buffers in Hydra: one pass per render
// product, which prepares the product's sample passes
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md) for
// the devices, which render the products of up to two frames at once, each
// moving to the next product, or the next frame, as it finds no pass left
// in its own (src/delegate/frame_render.h); then, once every device has
// returned from it, merges the product's films and denoises its color when it
// asks for it. And the render buffers it fills, float32 over the product's data
// window, created by the delegate rather than as bprims.
//
// A render buffer holds one render var of a product, one quantity per pixel
// (see include/umbra/render/render_vars.h); Hydra binds it to the pass by its
// AOV name. The devices split the product's samples per pixel into sample
// passes, which they take from one shared counter and render into their
// films as running means; once every device is done, the pass merges the
// films into the render buffers, each pixel the mean of the devices' means
// weighted by their passes (see include/umbra/device/host_film.h and
// include/umbra/device/film.h). The denoise needs the final image, so it
// runs on the merged buffers (see include/umbra/render/denoiser.h).

#ifndef UMBRA_DELEGATE_RENDER_PASS_H_
#define UMBRA_DELEGATE_RENDER_PASS_H_

#include <pxr/base/gf/vec3i.h>
#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/renderPass.h>
#include <pxr/imaging/hd/renderPassState.h>
#include <pxr/imaging/hd/rprimCollection.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "frame_progress.h"
#include "frame_render.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/device.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/device/product_passes.h"
#include "umbra/render/denoiser.h"
#include "umbra/render/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The render buffer of one render var of a product: float32, with 1 to 4
// channels per pixel, over the product's data window, the pixels row by row
// from its top left. It lives in host memory, and is always mapped.
class RenderBuffer final : public pxr::HdRenderBuffer {
 public:
  // An empty buffer, named `buffer_id`; Allocate gives it its pixels.
  explicit RenderBuffer(const pxr::SdfPath& buffer_id);

  // Allocates `dimensions` (width, height, 1) pixels of `format`, a float32
  // format, and sets them to 0. Fails for another format, a depth other
  // than 1, or multisampling.
  bool Allocate(const pxr::GfVec3i& dimensions, pxr::HdFormat format,
                // NOLINTNEXTLINE(umbra-bool-parameter): Hydra's interface.
                bool multi_sampled) override;
  [[nodiscard]] unsigned int GetWidth() const override;
  [[nodiscard]] unsigned int GetHeight() const override;
  // Always 1: a render buffer is a 2D image.
  [[nodiscard]] unsigned int GetDepth() const override;
  [[nodiscard]] pxr::HdFormat GetFormat() const override;
  // Always false: each pixel holds one value per channel, already filtered.
  [[nodiscard]] bool IsMultiSampled() const override;
  // The pixels, in host memory: mapping copies nothing, and Unmap does
  // nothing.
  void* Map() override;
  void Unmap() override;
  [[nodiscard]] bool IsMapped() const override;
  // Nothing to resolve, as nothing is multisampled.
  void Resolve() override;
  // Always true: a render pass returns only once the product has rendered,
  // so its buffers hold the final pixels.
  [[nodiscard]] bool IsConverged() const override;

  // Its values: width × height × channels floats, valid until the next
  // Allocate; the merge of the devices' films writes them.
  [[nodiscard]] std::span<float> pixels() UMBRA_LIFETIMEBOUND {
    return pixels_;
  }
  [[nodiscard]] std::span<const float> pixels() const UMBRA_LIFETIMEBOUND {
    return pixels_;
  }
  // The values per pixel, 1 to 4; 0 before Allocate.
  [[nodiscard]] std::uint32_t channels() const { return channels_; }

 protected:
  // NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp): the
  // name of the method OpenUSD has render buffers override.
  // Frees the pixels, leaving the buffer as constructed.
  void _Deallocate() override;
  // NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)

 private:
  // In pixels: the product's data window.
  unsigned int width_ = 0;
  unsigned int height_ = 0;
  // See channels().
  std::uint32_t channels_ = 0;
  // The float32 format of channels_; invalid before Allocate.
  pxr::HdFormat format_ = pxr::HdFormatInvalid;
  // Row by row from the data window's top left, the channels of a pixel
  // together.
  std::vector<float> pixels_;
};

// The render buffers a denoise reads, those of the "color", "albedo" and
// "normal" AOVs, and those it writes, of the "denoised" AOVs.
// A product may bind several of each; the denoise reads the first of each
// input and fills every output alike.
struct DenoiseBuffers {
  // The noisy color, RGBA; null when none is bound.
  const RenderBuffer* UMBRA_NULLABLE color = nullptr;
  // The auxiliary features, RGB; null when none is bound.
  const RenderBuffer* UMBRA_NULLABLE albedo = nullptr;
  const RenderBuffer* UMBRA_NULLABLE normal = nullptr;
  // Every denoised buffer, RGBA; empty when the product denoises
  // nothing.
  std::vector<RenderBuffer*> outputs;
};

// How the render of a product is followed from outside the render pass: a
// checkpoint reads its progress (include/umbra/delegate/checkpoint.h).
struct ProductTracking {
  // What a checkpoint reads the progress of the product's frame from; null
  // when nothing does. It outlives the render.
  FrameProgress* UMBRA_NULLABLE progress = nullptr;
  // The product's index among the frame's, in `progress`.
  std::size_t index = 0;
  // The product as the checkpoint of a resumed run holds it, whose film the
  // render starts from: it renders only the passes the film does not hold,
  // and merges the film with the devices'. Null for a product rendered from
  // nothing. It outlives the render.
  const CheckpointProduct* UMBRA_NULLABLE resumed = nullptr;
  // Where the passes of the frame's products come from and their merged
  // films go, when another machine hands the passes out; null for a
  // product of a counter of its own. It outlives the render.
  device::ProductPasses* UMBRA_NULLABLE passes = nullptr;
  // The feed of this product's passes, `passes`' for its index; null when
  // `passes` is.
  device::PassFeed* UMBRA_NULLABLE feed = nullptr;
};

// The source a device renders for the render var whose AOV is `name`; none
// for denoised, lpe, primvar and a name umbra does not know, whose
// buffers no device fills.
[[nodiscard]] std::optional<device::VarSource> RenderedSourceOf(
    const pxr::TfToken& name);

// The float32 format of `channels` channels, 1 to 4; HdFormatInvalid for
// any other count.
[[nodiscard]] pxr::HdFormat FloatFormat(std::uint32_t channels);

// The name of the AOV of a var of `source`, which binds its render buffer:
// "color", "depth", "normal", "albedo"; "denoised" for those the pass
// denoises, and "lpe" and "primvar" for those that no device renders.
[[nodiscard]] pxr::TfToken AovName(RenderVarSource source);

// The render pass of one render product. Each Execute prepares the product
// SetProduct gave it, for the devices to render into the render buffers
// bound to the pass state's AOVs, those of AOVs no device renders left at
// 0: its frame parameters, its pass counter, one film per device. The
// render task then hands every product of the frame to the devices
// (FramePipeline), and tells each pass as its product starts, becomes the
// oldest and is finished. Its render is a phase, "Rendering <file>", whose
// sample passes the devices count, "37/256 spp", from the first device that
// starts it; its line shows once the product is the oldest, after the lines
// of the products before it, and ends with the pixels; the merge of the
// devices' films that follows is timed with no line.
// When a "denoised" AOV is bound, it then denoises the buffer of the
// "color" AOV into it, with those of "albedo" and "normal", on the whole
// image in host memory, as a phase of its own, "Denoising <file>", which
// counts its pixels. Each phase keeps its figures in the product's
// statistics as it ends. A display, if SetProduct gives one, shows the
// product from when it is the oldest, as its passes render, from a host
// thread of its own that merges the devices' films every few hundred
// milliseconds, then once merged, and once more when it has been denoised.
// When SetProduct's tracking gives a progress, the pass tells it as the
// product starts and ends, with the passes its buffers hold, so that a
// checkpoint can read it, and asks the devices for copies of their films
// when a checkpoint does. A product whose counter was stopped, as a run
// asked to stop stops it, is merged, and not denoised. A product whose
// tracking gives it a feed, as on a render node, takes its passes from the
// feed, whatever their number, and its devices swap and zero into their
// films, which the tracking's ProductPasses takes as partial films while
// they render and once more as the product ends (device::PartialFilms),
// instead of merging and denoising them: whoever handed the passes out
// folds the partial films and denoises them.
class RenderPass final : public pxr::HdRenderPass {
 public:
  // Renders on `devices`, which outlive it. `collection` is Hydra's and
  // unused: the devices render whatever the commit gave them.
  RenderPass(pxr::HdRenderIndex* index,
             const pxr::HdRprimCollection& collection,
             std::span<device::Device* const> devices UMBRA_LIFETIMEBOUND);
  RenderPass(const RenderPass&) = delete;
  RenderPass& operator=(const RenderPass&) = delete;
  RenderPass(RenderPass&&) = delete;
  RenderPass& operator=(RenderPass&&) = delete;
  ~RenderPass() override;

  // The product the next Execute prepares, with the frame parameters of the
  // frame, which give the shutter, the statistics its phases fill, the
  // denoiser of its denoised vars, if it has any, and the display that
  // shows it, if any; all outlive its render.
  void SetProduct(
      const RenderProduct& product UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const device::FrameParameters& frame UMBRA_LIFETIME_CAPTURE_BY_THIS,
      render::ProductStatistics& statistics UMBRA_LIFETIME_CAPTURE_BY_THIS,
      render::Denoiser* UMBRA_NULLABLE denoiser UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Display* UMBRA_NULLABLE display UMBRA_LIFETIME_CAPTURE_BY_THIS);
  // How the next Execute's product is followed; nothing follows it until
  // this is called.
  void SetTracking(ProductTracking tracking);

  // The devices it renders on.
  [[nodiscard]] std::span<device::Device* const> devices() const {
    return devices_;
  }

  // The render of the product the last Execute prepared, for the
  // FramePipeline; null when none is prepared: before Execute, when it
  // failed, as TakeResult then says, and once the product is finished. It
  // stays valid until Finish.
  [[nodiscard]] const ProductRender* UMBRA_NULLABLE render() const;

  // The product starts, on the thread of the first device to reach it:
  // its phase begins, counting the passes rendered, and the progress, if
  // any, is told. See ProductEvents::Started.
  void Start();
  // The product is the oldest of the frame not finished, on the calling
  // thread: its phase shows its line, and the display, if any, the product.
  void Show();
  // Every device has returned from the product, which ended as `end`, the
  // last at `returned`, on the calling thread: unless it was not started or
  // failed, merges the devices' films into the render buffers and, unless
  // it was stopped, denoises it; tells the progress, if any, how it ended,
  // and keeps the result for TakeResult. A failed product's error is the
  // failing device's, which the FramePipeline gives.
  void Finish(ProductEnd end, std::chrono::steady_clock::time_point returned);

  // What the last Execute and Finish gave: fails with kUnavailable when no
  // device took the passes, with the denoiser's error, or with what
  // stopped Execute.
  [[nodiscard]] std::expected<void, core::Error> TakeResult();

 protected:
  // NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp): the
  // name of the method OpenUSD has render passes override.
  // Prepares the render of the product SetProduct gave into the buffers
  // `state` binds, keeping a failure for TakeResult; ignores `render_tags`,
  // which the sync has already applied.
  void _Execute(const pxr::HdRenderPassStateSharedPtr& state,
                const pxr::TfTokenVector& render_tags) override;
  // NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)

 private:
  // The product's render, as Execute prepares it; defined in the source.
  struct Prepared;

  // Ends the tracking of `prepared`'s product, which ended as `end`, the
  // last device at `returned`, and, unless it failed or never started,
  // merges its films and denoises the merge unless the product was
  // stopped; with the tracking's ProductPasses, it leaves the films to it,
  // which takes their last partial film as `prepared` goes. Gives the
  // merge's or the denoise's failure.
  [[nodiscard]] std::expected<void, core::Error> Conclude(
      Prepared& prepared, ProductEnd end,
      std::chrono::steady_clock::time_point returned);
  // Merges the films of `prepared`'s product, which ended as `end`, the
  // last device at `returned`, keeping the render's and the merge's
  // figures in the product's statistics; fails with kUnavailable when no
  // device took its passes. Gives the passes merged: none with the
  // tracking's ProductPasses, which merges the films itself.
  [[nodiscard]] std::expected<device::PassRanges, core::Error> Merge(
      Prepared& prepared, ProductEnd end,
      std::chrono::steady_clock::time_point returned);
  // For a resumed product, writes its checkpoint's film into the last of
  // `prepared`'s films, one more than the devices, and marks the last of
  // its watches done, as no device renders into it. Fails when the
  // checkpoint's product is not this one.
  [[nodiscard]] std::expected<void, core::Error> StartFilms(
      Prepared& prepared) const;
  // Tells the progress, if any, that the product has ended: its render
  // buffers, those of `vars`, hold the passes of `merged`, or it failed.
  void EndTracking(const std::expected<device::PassRanges, core::Error>& merged,
                   std::span<const device::FilmVar> vars) const;
  // Denoises the product's color into `buffers`' outputs, if any.
  [[nodiscard]] std::expected<void, core::Error> Denoise(
      const DenoiseBuffers& buffers);

  // The devices that render, each on a host thread of its own.
  std::span<device::Device* const> devices_;
  // What SetProduct gave: null until it is called; product_, frame_ and
  // statistics_ must not be null at Execute.
  const RenderProduct* UMBRA_NULLABLE product_ = nullptr;
  const device::FrameParameters* UMBRA_NULLABLE frame_ = nullptr;
  render::ProductStatistics* UMBRA_NULLABLE statistics_ = nullptr;
  render::Denoiser* UMBRA_NULLABLE denoiser_ = nullptr;
  Display* UMBRA_NULLABLE display_ = nullptr;
  ProductTracking tracking_;
  // The product's render, from Execute to Finish.
  std::unique_ptr<Prepared> prepared_;
  // What the last Execute and Finish gave, until TakeResult takes it.
  std::optional<std::expected<void, core::Error>> result_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_RENDER_PASS_H_
