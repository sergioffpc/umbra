// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's render pass and render buffers. In Hydra, a render pass is what makes
// one image from the synced prims, and a render buffer is the memory that a
// part of the image goes into.
//
// One render pass, one product. A frame may write several images, its render
// products. umbra has one render pass for each. A product has one render buffer
// for each quantity that it holds, such as color or depth
// (include/umbra/contract/product/render_vars.h). Hydra calls such a quantity
// an AOV, and names each buffer by it. A buffer covers the product's data
// window, the rectangle of pixels that is rendered, with floats.
//
// The render pass renders nothing itself. Its Execute only prepares the product
// for the devices and returns. The devices render the frame's products in
// order, on threads of their own. A device goes on to the next product once the
// one it is on has no work left for it
// (include/umbra/device/pipeline/frame_render.h).
//
// What the devices share out. An image is rendered in sample passes: each pass
// adds one sample to every pixel
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). On a
// render node, the passes of a product flow like this:
//
// 1. The coordinator node hands them out in blocks.
// 2. A block goes to the product's counter, which the devices take passes from.
// 3. Each device renders into a film of its own. It holds, for each pixel, the
//    mean of its samples so far.
// 4. From time to time, the films of the devices are merged into the render
//    buffers. This is a partial film. A pixel's value is the mean of the
//    devices' means, each counted by its number of samples.
// 5. The partial film goes to the coordinator node
//    (include/umbra/contract/pass/product_passes.h). It adds all of them up,
//    removes the noise, and writes the file.
//
// For example, one device has a mean of 0.4 from 30 samples, and another 0.8
// from 10. The pixel is then (0.4 · 30 + 0.8 · 10) / 40 = 0.5.
//
// The coordinator node may need a quantity to remove the noise that the product
// itself does not hold. Such a quantity has a render buffer too.

#pragma once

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

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_carry.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/frame_render.h"
#include "umbra/render/frontend/delegate/render_settings.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// The render buffer of one render var of a product. It holds float32, with 1
// to 4 channels per pixel, over the product's data window. The pixels run row
// by row from the window's top left. It lives in host memory, and is always
// mapped.
class RenderBuffer final : public pxr::HdRenderBuffer {
 public:
  // An empty buffer, named `buffer_id`. Allocate gives it its pixels.
  explicit RenderBuffer(const pxr::SdfPath& buffer_id);

  // Allocates `dimensions` (width, height, 1) pixels of `format`, a float32
  // format, and sets them to 0. It fails for another format, a depth other
  // than 1, or multisampling.
  bool Allocate(const pxr::GfVec3i& dimensions, pxr::HdFormat format,
                // NOLINTNEXTLINE(custom-umbra-bool-parameter): Hydra's API.
                bool multi_sampled) override;
  [[nodiscard]] unsigned int GetWidth() const override;
  [[nodiscard]] unsigned int GetHeight() const override;
  // Always 1, because a render buffer is a 2D image.
  // NOLINTNEXTLINE(custom-umbra-unit-geometry): Hydra's interface, in pixels.
  [[nodiscard]] unsigned int GetDepth() const override;
  [[nodiscard]] pxr::HdFormat GetFormat() const override;
  // Always false. Each pixel holds one value per channel, already filtered.
  [[nodiscard]] bool IsMultiSampled() const override;
  // The pixels, in host memory. Mapping copies nothing, and Unmap does
  // nothing.
  void* Map() override;
  void Unmap() override;
  [[nodiscard]] bool IsMapped() const override;
  // Does nothing, because nothing is multisampled.
  void Resolve() override;
  // Always true. A buffer holds a partial film's merge, which is whole as it
  // is.
  [[nodiscard]] bool IsConverged() const override;

  // The buffer's values: width × height × channels floats. They are valid
  // until the next Allocate. The merge of a partial film writes them.
  [[nodiscard]] std::span<float> pixels() UMBRA_LIFETIMEBOUND {
    return pixels_;
  }
  [[nodiscard]] std::span<const float> pixels() const UMBRA_LIFETIMEBOUND {
    return pixels_;
  }
  // The values per pixel, 1 to 4. It is 0 before Allocate.
  [[nodiscard]] base::quantity::ChannelCount channels() const {
    return channels_;
  }

 protected:
  // NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp): the
  // name of the method OpenUSD has render buffers override.
  // Frees the pixels, and leaves the buffer as constructed.
  void _Deallocate() override;
  // NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)

 private:
  // The size of the product's data window: its columns, then its rows.
  base::math::Vector2i<base::math::Raster> size_;
  // See channels().
  base::quantity::ChannelCount channels_;
  // The float32 format of channels_. It is invalid before Allocate.
  pxr::HdFormat format_ = pxr::HdFormatInvalid;
  // The pixels, row by row from the data window's top left. The channels of
  // a pixel sit together.
  std::vector<float> pixels_;
};

// Where a product's passes come from and where its films go:
//
// - the render node's ProductPasses;
// - the product's index among the frame's products there;
// - the feed of its passes, ProductPasses::FeedOf of that index.
//
// All of them outlive the product's render.
struct ProductSource {
  // See ProductSource.
  contract::pass::ProductPasses* passes;
  base::quantity::ProductIndex index;
  contract::pass::PassFeed* feed;
};

// The source that a device renders for the render var with the AOV name
// `name`. It is empty for denoised, lpe, primvar and a name that umbra does
// not know. No device fills their buffers.
[[nodiscard]] std::optional<contract::product::VarSource> RenderedSourceOf(
    const pxr::TfToken& name);

// The float32 format of `channels` channels, 1 to 4. It is HdFormatInvalid
// for any other count.
[[nodiscard]] pxr::HdFormat FloatFormat(base::quantity::ChannelCount channels);

// The AOV name of a render var of `source`, which binds its render buffer.
// It is "color", "depth", "normal" or "albedo". It is "denoised" for the
// vars that the coordinator node denoises. It is "lpe" or "primvar" for vars
// that no device renders.
[[nodiscard]] pxr::TfToken AovName(RenderVarSource source);

// The render pass of one render product. Each Execute prepares the product
// that SetProduct gave it. The devices render it into the render buffers
// bound to the pass state's AOV names. The buffers of vars that no device
// renders stay at 0. Execute prepares:
//
// - the product's frame parameters;
// - its pass counter, fed by its source's feed, whatever the number of
//   passes the feed hands out;
// - one host film per device. The devices swap and zero them. The source's
//   ProductPasses takes them as partial films while the devices render, and
//   once more as the product ends (contract::pass::PartialFilms). The films
//   take the memory of the product's frame before, and give theirs to the
//   next frame of the product once its last partial film is sent
//   (contract::film::FilmCarry).
//
// The render task then hands every product of the frame to the devices
// (FramePipeline). It tells each pass as its product starts, becomes the
// oldest, and is finished.
//
// The product's render is a phase, "Rendering <file>". The devices count its
// sample passes, as in "37/256 spp", from the first device that starts it.
// The phase's line shows once the product is the oldest, after the lines of
// the products before it. The line ends with the pixels. As the phase ends,
// it keeps its figures in the product's statistics. The figures are each
// device's passes, time, and waits for passes.
class RenderPass final : public pxr::HdRenderPass {
 public:
  // Renders on `devices`, whose host films `carry` carries from frame to
  // frame. Both outlive the pass. `collection` is Hydra's and unused. The
  // devices render whatever the commit gave them.
  RenderPass(
      pxr::HdRenderIndex* index, const pxr::HdRprimCollection& collection,
      std::span<device::pipeline::Device* const> devices UMBRA_LIFETIMEBOUND,
      contract::film::FilmCarry& carry UMBRA_LIFETIMEBOUND);
  RenderPass(const RenderPass&) = delete;
  RenderPass& operator=(const RenderPass&) = delete;
  RenderPass(RenderPass&&) = delete;
  RenderPass& operator=(RenderPass&&) = delete;
  ~RenderPass() override;

  // Sets the product that the next Execute prepares. `frame` is the frame's
  // parameters, which give the shutter. `statistics` is what the product's
  // phase fills. `source` says where its passes come from and its films go.
  // All of them outlive the product's render.
  void SetProduct(const RenderProduct& product UMBRA_LIFETIME_CAPTURE_BY_THIS,
                  const contract::product::FrameParameters& frame
                      UMBRA_LIFETIME_CAPTURE_BY_THIS,
                  contract::metric::ProductStatistics& statistics
                      UMBRA_LIFETIME_CAPTURE_BY_THIS,
                  ProductSource source);

  // The render of the product that the last Execute prepared, for the
  // FramePipeline. It stays valid until Finish. It is null when none is
  // prepared:
  //
  // - before Execute;
  // - when Execute failed, as TakeResult then says;
  // - once the product is finished.
  [[nodiscard]] const device::pipeline::ProductRender* UMBRA_NULLABLE
  render() const;

  // Starts the product, on the thread of the first device to reach it. The
  // product's phase begins, and counts the passes rendered. See
  // ProductEvents::Started.
  void Start();
  // Shows the product's line, on the calling thread, once the product is the
  // oldest of the frame not finished.
  void Show();
  // Finishes the product on the calling thread, once every device has
  // returned from it. The product ended as `end`, and the last device
  // returned at `returned`. Unless the product was not started or failed,
  // Finish ends its phase and keeps its figures. Then the source's
  // ProductPasses takes the last of its partial films. A failed product's
  // error is the failing device's, which the FramePipeline gives.
  void Finish(device::pipeline::ProductEnd end,
              std::chrono::steady_clock::time_point returned);

  // What the last Execute and Finish gave. It fails with what stopped
  // Execute.
  [[nodiscard]] std::expected<void, base::core::Error> TakeResult();

 protected:
  // NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp): the
  // name of the method OpenUSD has render passes override.
  // Prepares the render of the product that SetProduct gave, into the
  // buffers that `state` binds. It keeps a failure for TakeResult. It
  // ignores `render_tags`, which the sync has already applied.
  void _Execute(const pxr::HdRenderPassStateSharedPtr& state,
                const pxr::TfTokenVector& render_tags) override;
  // NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)

 private:
  // The product's render, as Execute prepares it. It is defined in the
  // source.
  struct Prepared;

  // Ends the phase of `prepared`'s product, which ended as `end`. The last
  // device returned at `returned`. It keeps the render's figures in the
  // product's statistics.
  void Conclude(Prepared& prepared, device::pipeline::ProductEnd end,
                std::chrono::steady_clock::time_point returned);

  // The devices that render, each on a host thread of its own.
  std::span<device::pipeline::Device* const> devices_;
  // What carries the host films from frame to frame.
  contract::film::FilmCarry* carry_;
  // What SetProduct gave. They are null until SetProduct, and must not be
  // null at Execute.
  const RenderProduct* UMBRA_NULLABLE product_ = nullptr;
  const contract::product::FrameParameters* UMBRA_NULLABLE frame_ = nullptr;
  contract::metric::ProductStatistics* UMBRA_NULLABLE statistics_ = nullptr;
  std::optional<ProductSource> source_;
  // The product's render, from Execute to Finish.
  std::unique_ptr<Prepared> prepared_;
  // What the last Execute and Finish gave, until TakeResult takes it.
  std::optional<std::expected<void, base::core::Error>> result_;
};

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
