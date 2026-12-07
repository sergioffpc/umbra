// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's render pass and render buffers in Hydra: one pass per render
// product, which prepares the product's sample passes
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md) for
// the devices, which render a frame's products in order, each moving to
// the next product as it finds no pass left in its own
// (src/delegate/frame_render.h). And the render buffers it fills, float32
// over the product's data window, created by the delegate rather than as
// bprims.
//
// A render buffer holds one render var of a product, one quantity per pixel
// (see include/umbra/render/render_vars.h); Hydra binds it to the pass by its
// AOV name. On a render node, the coordinator hands out the product's
// sample passes in blocks, which feed the counter the devices take them
// from, and the devices render them into their films as running means; a
// partial film merges the films the devices handed over, each pixel the
// mean of the devices' means weighted by their counts of it, into the render
// buffers, from which it goes to the coordinator (see
// include/umbra/device/product_passes.h and include/umbra/device/film.h).
// The coordinator folds the partial films, denoises and writes them; the
// buffers of the denoise's inputs the product has no var of are there for
// it.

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

#include "frame_render.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/device.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/product_passes.h"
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
  // Always true: what a buffer holds is a partial film's merge, whole as it
  // is.
  [[nodiscard]] bool IsConverged() const override;

  // Its values: width × height × channels floats, valid until the next
  // Allocate; the merge of a partial film writes them.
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

// Where a product's passes come from and where its films go: the render
// node's ProductPasses, the product's index among the frame's there, and
// the feed of its passes, ProductPasses::FeedOf of that index. All outlive
// the product's render.
struct ProductSource {
  // See ProductSource.
  device::ProductPasses* passes;
  std::size_t index;
  device::PassFeed* feed;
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
// "color", "depth", "normal", "albedo"; "denoised" for those the
// coordinator denoises, and "lpe" and "primvar" for those that no device
// renders.
[[nodiscard]] pxr::TfToken AovName(RenderVarSource source);

// The render pass of one render product. Each Execute prepares the product
// SetProduct gave it, for the devices to render into the render buffers
// bound to the pass state's AOVs, those of AOVs no device renders left at
// 0: its frame parameters, its pass counter, fed by its source's feed,
// whatever the number of passes it hands out, and one film per device,
// which the devices swap and zero, and which the source's ProductPasses
// takes as partial films while they render and once more as the product
// ends (device::PartialFilms). The render task then hands every product of
// the frame to the devices (FramePipeline), and tells each pass as its
// product starts, becomes the oldest and is finished. Its render is a
// phase, "Rendering <file>", whose sample passes the devices count, "37/256
// spp", from the first device that starts it; its line shows once the
// product is the oldest, after the lines of the products before it, and
// ends with the pixels. The phase keeps its figures, each device's passes,
// time and waits for passes, in the product's statistics as it ends.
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
  // frame, which give the shutter, the statistics its phase fills, and
  // where its passes come from and its films go; all outlive its render.
  void SetProduct(
      const RenderProduct& product UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const device::FrameParameters& frame UMBRA_LIFETIME_CAPTURE_BY_THIS,
      render::ProductStatistics& statistics UMBRA_LIFETIME_CAPTURE_BY_THIS,
      ProductSource source);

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
  // its phase begins, counting the passes rendered. See
  // ProductEvents::Started.
  void Start();
  // The product is the oldest of the frame not finished, on the calling
  // thread: its phase shows its line.
  void Show();
  // Every device has returned from the product, which ended as `end`, the
  // last at `returned`, on the calling thread: unless it was not started or
  // failed, ends its phase, keeping its figures, and has the source's
  // ProductPasses take the last of its partial films. A failed product's
  // error is the failing device's, which the FramePipeline gives.
  void Finish(ProductEnd end, std::chrono::steady_clock::time_point returned);

  // What the last Execute and Finish gave: fails with what stopped
  // Execute.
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

  // Ends the phase of `prepared`'s product, which ended as `end`, the last
  // device at `returned`, keeping the render's figures in the product's
  // statistics.
  void Conclude(Prepared& prepared, ProductEnd end,
                std::chrono::steady_clock::time_point returned);

  // The devices that render, each on a host thread of its own.
  std::span<device::Device* const> devices_;
  // What SetProduct gave: null until it is called, and must not be at
  // Execute.
  const RenderProduct* UMBRA_NULLABLE product_ = nullptr;
  const device::FrameParameters* UMBRA_NULLABLE frame_ = nullptr;
  render::ProductStatistics* UMBRA_NULLABLE statistics_ = nullptr;
  std::optional<ProductSource> source_;
  // The product's render, from Execute to Finish.
  std::unique_ptr<Prepared> prepared_;
  // What the last Execute and Finish gave, until TakeResult takes it.
  std::optional<std::expected<void, core::Error>> result_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_RENDER_PASS_H_
