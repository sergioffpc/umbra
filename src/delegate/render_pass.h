// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's render pass and render buffers in Hydra: one pass per render
// product, which runs every device on a host thread of its own over the
// product's sample passes
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md), then
// denoises the product's color when it asks for it, and the render buffers
// it fills, float32 over the product's data window, created by the delegate
// rather than as bprims.
//
// A render buffer holds one render var of a product, one quantity per pixel
// (see src/delegate/render_vars.h); Hydra binds it to the pass by its AOV
// name. The devices split the product's samples per pixel into sample
// passes, which they take from one shared counter and render into their
// films as running means; once every device is done, the pass merges the
// films into the render buffers, each pixel the mean of the devices' means
// weighted by their passes (see include/umbra/device/device.h and
// include/umbra/device/film.h). The denoise needs the final image, so it
// runs on the merged buffers (see src/delegate/denoiser.h).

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

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

#include "denoiser.h"
#include "frame_progress.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/device.h"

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
// checkpoint reads its progress, and the run may ask it to stop
// (include/umbra/delegate/checkpoint.h).
struct ProductTracking {
  // What a checkpoint reads the product's progress from; null when nothing
  // does. It outlives the render.
  FrameProgress* UMBRA_NULLABLE progress = nullptr;
  // The product's index among the frame's, in `progress`.
  std::size_t index = 0;
  // What asks the run to stop; null when nothing does. It outlives the
  // render.
  const RunControl* UMBRA_NULLABLE control = nullptr;
  // The product as the checkpoint of a resumed run holds it, whose film the
  // render starts from: it renders only the passes the film does not hold,
  // and merges the film with the devices'. Null for a product rendered from
  // nothing. It outlives the render.
  const CheckpointProduct* UMBRA_NULLABLE resumed = nullptr;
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

// The render pass of one render product. Each Execute renders the product
// SetProduct gave it, on every device at once, into the render buffers bound
// to the pass state's AOVs, those of AOVs no device renders left at 0, as a
// phase of the render, "Rendering <file>", whose sample passes the devices
// count, "37/256 spp", and whose line ends with the pixels; the merge of the
// devices' films that follows is timed with no line.
// When a "denoised" AOV is bound, it then denoises the buffer of the
// "color" AOV into it, with those of "albedo" and "normal", on the whole
// image in host memory, as a phase of its own, "Denoising <file>", which
// counts its pixels. Each phase keeps its figures in the product's
// statistics as it ends. A display, if SetProduct gives one, shows the whole
// product as its passes render, from a host thread of its own that merges
// the devices' films every few hundred milliseconds, then once merged, and
// once more when it has been denoised.
// When SetProduct's tracking gives a progress, the pass tells it as the
// product starts and ends, with the passes its buffers hold, so that a
// checkpoint can read it, and asks the devices for copies of their films
// when a checkpoint does. When it gives a run control, a host thread of its
// own watches it while the devices render, and stops the product's counter
// once the run is asked to stop: the devices finish their batches, the
// films are merged, and the product is not denoised.
class RenderPass final : public pxr::HdRenderPass {
 public:
  // Renders on `devices`, which outlive it. `collection` is Hydra's and
  // unused: the devices render whatever the commit gave them.
  RenderPass(pxr::HdRenderIndex* index,
             const pxr::HdRprimCollection& collection,
             std::span<device::Device* const> devices UMBRA_LIFETIMEBOUND);

  // The product the next Execute renders, with the frame parameters of the
  // frame, which give the shutter, the statistics its phases fill, the
  // denoiser of its denoised vars, if it has any, and the display that
  // shows it, if any; all outlive that Execute.
  void SetProduct(
      const RenderProduct& product UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const device::FrameParameters& frame UMBRA_LIFETIME_CAPTURE_BY_THIS,
      ProductStatistics& statistics UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Denoiser* UMBRA_NULLABLE denoiser UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Display* UMBRA_NULLABLE display UMBRA_LIFETIME_CAPTURE_BY_THIS);
  // How the next Execute's product is followed; nothing follows it until
  // this is called.
  void SetTracking(ProductTracking tracking);

  // What the last Execute gave: fails with the first device's error, in
  // order, naming it, with kUnavailable when no device took the passes, or
  // with the denoiser's error.
  [[nodiscard]] std::expected<void, core::Error> TakeResult();

 protected:
  // NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp): the
  // name of the method OpenUSD has render passes override.
  // Renders, then denoises, the product SetProduct gave into the buffers
  // `state` binds, keeping the result for TakeResult; ignores `render_tags`,
  // which the sync has already applied.
  void _Execute(const pxr::HdRenderPassStateSharedPtr& state,
                const pxr::TfTokenVector& render_tags) override;
  // NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)

 private:
  // Renders the product on every device, merges their films into the
  // render buffers of `vars`, and shows `shown`, every var's buffer, on the
  // display; tells the progress, if any, as it starts and ends.
  [[nodiscard]] std::expected<void, core::Error> Render(
      std::span<const device::FilmVar> vars,
      std::span<const RenderedVar> shown);
  // Renders the product, as Render does, with `frame`, whose films are laid
  // out as `layout` and copied when `copies` asks.
  [[nodiscard]] std::expected<void, core::Error> RenderOnce(
      const device::FrameParameters& frame, const device::FilmLayout& layout,
      device::CopyRequest& copies, std::span<const device::FilmVar> vars,
      std::span<const RenderedVar> shown);
  // Starts watching the devices in `watches`, one per film of `films`;
  // for a resumed product, writes its checkpoint's film, laid out as
  // `layout` for `frame`, into the last of `films`, one more than the
  // devices, and marks the last of `watches` done, as no device renders
  // into it. Fails when the checkpoint's product is not this one.
  [[nodiscard]] std::expected<void, core::Error> StartFilms(
      const device::FrameParameters& frame, const device::FilmLayout& layout,
      std::span<device::HostFilm> films, std::span<DeviceWatch> watches) const;
  // Tells the progress, if any, that the product starts rendering from
  // `rendering`.
  void BeginTracking(const RenderingProduct& rendering) const;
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
  ProductStatistics* UMBRA_NULLABLE statistics_ = nullptr;
  Denoiser* UMBRA_NULLABLE denoiser_ = nullptr;
  Display* UMBRA_NULLABLE display_ = nullptr;
  ProductTracking tracking_;
  // How the last Execute's product ended: whole, or with its counter
  // stopped, so that it holds fewer passes than it asks for.
  enum class ProductEnd : std::uint8_t { kWhole, kStopped };
  ProductEnd end_ = ProductEnd::kWhole;
  // What the last Execute gave, until TakeResult takes it.
  std::optional<std::expected<void, core::Error>> result_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_RENDER_PASS_H_
