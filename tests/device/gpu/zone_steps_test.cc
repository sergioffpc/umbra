// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a GPU device's host thread renders the zones it takes, step by
// step (src/device/gpu/zone_steps.h). A fake GPU stands in for the module: it
// adds each step's passes to the counts of the zone's pixels, in a film of its
// own. So the tests run on a machine without a GPU, and check what the host
// thread asks of the GPU: which steps, when the film goes, when it starts again
// from zero, and which passes a GPU that fails gives back to another.

#include "zone_steps.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/film_schedule.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/device/gpu/module_abi.h"

namespace umbra::device::gpu::internal {
namespace {

using ::umbra::base::quantity::PassCount;

using base::quantity::ImageTileIndex;
using base::quantity::PassIndex;
using base::quantity::SampleCount;
using contract::film::PassBatch;
using contract::film::ZonePasses;
using contract::pass::TakenZone;
using contract::product::Zone;

// A window of 320 × 256 pixels: 20 × 16 = 320 image tiles. A GPU takes them as
// a zone of 256 image tiles and one of 64.
constexpr contract::product::PixelWindow kWindow{.first = {0, 0},
                                                 .end = {320, 256}};
constexpr std::size_t kPixels = 320 * 256;

// The zone of the whole image, and the two zones a GPU takes.
constexpr Zone kImage{.first = ImageTileIndex(0), .end = ImageTileIndex(320)};
constexpr Zone kFirstZone{.first = ImageTileIndex(0),
                          .end = ImageTileIndex(256)};
constexpr Zone kSecondZone{.first = ImageTileIndex(256),
                           .end = ImageTileIndex(320)};

PassBatch Passes(std::uint32_t first, std::uint32_t end) {
  return {.first = PassIndex(first), .end = PassIndex(end)};
}

// A product of `samples` samples per pixel and a color, over kWindow.
struct Product {
  explicit Product(std::uint32_t samples) {
    frame.image.window = kWindow;
    frame.samples_per_pixel = SampleCount(samples);
    frame.vars = vars;
    layout = contract::film::PlanFilm(frame).value();
  }
  Product(const Product&) = delete;
  Product& operator=(const Product&) = delete;
  Product(Product&&) = delete;
  Product& operator=(Product&&) = delete;
  ~Product() = default;

  std::vector<float> color = std::vector<float>(kPixels * 4);
  std::array<contract::product::FilmVar, 1> vars{{{
      .source = contract::product::VarSource::kColor,
      .pixels = color,
      .channels = base::quantity::ChannelCount(4),
  }}};
  contract::product::FrameParameters frame;
  contract::film::FilmLayout layout;
};

// A GPU that adds the passes of each step to the counts of its zone's pixels,
// in a film of its own, and takes the mean 1 into each. It fails the step
// numbered `fail_at`, if any, and raises `copies`, if any, as it renders the
// step numbered `copy_at`.
class FakeGpu final : public GpuSteps {
 public:
  explicit FakeGpu(const Product& product)
      : layout_(product.layout),
        image_tiles_(contract::product::NumberImageTiles(
            kWindow, contract::product::kImageTileSize,
            product.frame.image_tile_order)),
        film_(product.layout.floats.Value(), 7.0F) {}

  std::expected<RenderedStep, base::core::Error> RenderStep(
      const TakenZone& step) override {
    const std::size_t number = steps.size();
    steps.push_back(step);
    if (fail_at == number) {
      return std::unexpected(
          base::core::Error(base::core::ErrorCode::kUnavailable, "lost"));
    }
    if (copy_at == number && copies != nullptr) {
      copies->Raise();
    }
    for (ImageTileIndex tile = step.zone.first; tile < step.zone.end; ++tile) {
      const contract::product::PixelWindow& window =
          image_tiles_.at(tile.Position());
      for (std::int32_t y = window.first.y(); y < window.end.y(); ++y) {
        for (std::int32_t x = window.first.x(); x < window.end.x(); ++x) {
          const auto pixel = static_cast<std::size_t>((y * 320) + x);
          film_.at(pixel) += static_cast<float>(step.passes.size().Value());
          for (const contract::film::FilmPlane& plane : layout_.Planes()) {
            film_.at(plane.offset.Position() + (pixel * 4)) = 1.0F;
          }
        }
      }
    }
    return RenderedStep();
  }

  std::expected<void, base::core::Error> CopyFilm(
      std::span<float> into) override {
    std::ranges::copy(std::span(film_).first(into.size()), into.begin());
    copied_after.push_back(steps.size());
    return {};
  }

  std::expected<void, base::core::Error> ClearFilm() override {
    std::ranges::fill(film_, 0.0F);
    cleared_after.push_back(steps.size());
    return {};
  }

  // The steps it was asked to render, in order.
  std::vector<TakenZone> steps;
  // The steps rendered before each copy of the film, and before each time
  // the film was set to zero.
  std::vector<std::size_t> copied_after;
  std::vector<std::size_t> cleared_after;
  // See the class description.
  std::optional<std::size_t> fail_at;
  std::optional<std::size_t> copy_at;
  contract::product::CopyRequest* copies = nullptr;

 private:
  contract::film::FilmLayout layout_;
  std::vector<contract::product::PixelWindow> image_tiles_;
  std::vector<float> film_;
};

// The passes `host` holds.
ZonePasses HeldBy(const contract::film::HostFilm& host) {
  ZonePasses held;
  host.Read([&held](const contract::film::FilmView& view) {
    if (view.zones != nullptr) {
      held = *view.zones;
    }
  });
  return held;
}

// The count of each pixel of `host`.
std::vector<float> CountsOf(const contract::film::HostFilm& host) {
  std::vector<float> counts;
  host.Read([&counts](const contract::film::FilmView& view) {
    const std::span<const float> plane = view.means.first(kPixels);
    counts.assign(plane.begin(), plane.end());
  });
  return counts;
}

// A feed that hands out its blocks, and takes back the passes that a GPU
// loses as blocks of their own, as a render node's feed has the coordinator
// node do. The passes lost of a zone are the last ones of the block that
// handed it out. It never waits.
class TakingBackFeed final : public contract::pass::PassFeed {
 public:
  explicit TakingBackFeed(std::deque<TakenZone> blocks)
      : blocks_(std::move(blocks)) {}

  TakenZone TakeZone(Zone /*image*/, const contract::pass::ZoneLimit& limit,
                     contract::pass::FeedIdle& /*idle*/) override {
    return TryTakeZone(limit);
  }

  TakenZone TryTakeZone(const contract::pass::ZoneLimit& /*limit*/) override {
    if (blocks_.empty()) {
      return {};
    }
    const TakenZone block = blocks_.front();
    blocks_.pop_front();
    ends_[block.zone.first.Value()] = block.passes.end;
    return block;
  }

  [[nodiscard]] bool CanTakeBack() const override { return true; }

  void Lost(const contract::film::LostPasses& lost) override {
    for (const contract::film::ZoneCount& zone : lost.passes.zones()) {
      const base::quantity::PassIndex end = EndOf(zone.zone);
      const base::quantity::PassIndex first =
          base::quantity::PassIndex() +
          ((end - base::quantity::PassIndex()) - zone.passes);
      blocks_.push_back(
          {.zone = zone.zone, .passes = {.first = first, .end = end}});
    }
  }

 private:
  // The end of the passes of the block that handed out the image tiles of
  // `zone`.
  [[nodiscard]] base::quantity::PassIndex EndOf(Zone zone) const {
    const auto after = ends_.upper_bound(zone.first.Value());
    return after == ends_.begin() ? base::quantity::PassIndex()
                                  : std::prev(after)->second;
  }

  std::deque<TakenZone> blocks_;
  // The end of the passes of each block handed out, by its first image tile.
  std::map<std::uint32_t, base::quantity::PassIndex> ends_;
};

// A GPU renders each zone it takes in steps of 16 passes, the last step to
// the zone's last pass. Its film holds every pass of every pixel at the end,
// and goes to the host once.
TEST(ZoneStepsTest, RendersEachZoneInStepsOf16Passes) {
  Product product(40);
  contract::pass::ImageTileCounter passes(SampleCount(40));
  contract::film::HostFilm host;
  contract::pass::BatchLog log{base::quantity::BatchCount(4)};
  FakeGpu gpu(product);

  ASSERT_TRUE(RenderZones(gpu, product.frame, passes, host, log).has_value());

  std::vector<std::pair<std::uint32_t, std::uint32_t>> steps;
  for (const TakenZone& step : gpu.steps) {
    steps.emplace_back(step.zone.first.Value(), step.passes.first.Value());
  }
  EXPECT_EQ(steps,
            (std::vector<std::pair<std::uint32_t, std::uint32_t>>{
                {0, 0}, {0, 16}, {0, 32}, {256, 0}, {256, 16}, {256, 32}}));
  EXPECT_EQ(gpu.steps.back().zone, kSecondZone);
  EXPECT_EQ(gpu.steps.back().passes.end, PassIndex(40));
  EXPECT_EQ(HeldBy(host).In(kImage), (PassCount(40)));
  EXPECT_EQ(CountsOf(host), std::vector<float>(kPixels, 40.0F));
  EXPECT_EQ(gpu.copied_after, (std::vector<std::size_t>{6}));
  EXPECT_EQ(log.passes(), base::quantity::PassCount(40));
}

// The film starts from zero, whatever the GPU's memory held before, so
// image tiles that the GPU never takes hold no sample of an earlier product.
TEST(ZoneStepsTest, StartsTheFilmAtZero) {
  Product product(16);
  TakingBackFeed feed({{.zone = kSecondZone, .passes = Passes(0, 16)}});
  contract::pass::ImageTileCounter passes(SampleCount(16), feed);
  contract::film::HostFilm host;
  contract::pass::BatchLog log{base::quantity::BatchCount(4)};
  FakeGpu gpu(product);

  ASSERT_TRUE(RenderZones(gpu, product.frame, passes, host, log).has_value());

  ASSERT_FALSE(gpu.cleared_after.empty());
  EXPECT_EQ(gpu.cleared_after.front(), 0U);
  const std::vector<float> counts = CountsOf(host);
  EXPECT_EQ(std::ranges::count(counts, 0.0F),
            static_cast<std::ptrdiff_t>(kPixels - (64 * 256)));
  EXPECT_EQ(std::ranges::count(counts, 16.0F), 64 * 256);
}

// A copy that the host asks for during a step goes after that step, with the
// passes rendered so far. The GPU then goes on with the same zone.
TEST(ZoneStepsTest, CopiesTheFilmBetweenTwoSteps) {
  Product product(48);
  contract::product::CopyRequest copies;
  product.frame.copies = &copies;
  contract::pass::ImageTileCounter passes(SampleCount(48));
  contract::film::HostFilm host;
  contract::pass::BatchLog log{base::quantity::BatchCount(4)};
  FakeGpu gpu(product);
  gpu.copies = &copies;
  gpu.copy_at = 1;

  ASSERT_TRUE(RenderZones(gpu, product.frame, passes, host, log).has_value());

  ASSERT_FALSE(gpu.copied_after.empty());
  EXPECT_EQ(gpu.copied_after.front(), 2U);
  EXPECT_EQ(gpu.steps.at(2).zone, kFirstZone);
  EXPECT_EQ(gpu.steps.at(2).passes.first, PassIndex(32));
}

// A schedule that asks for a partial film after every step, as a render
// node's does when films are due often.
class EveryStep final : public contract::product::FilmSchedule {
 public:
  explicit EveryStep(contract::product::CopyRequest& copies)
      : copies_(&copies) {}
  void AfterBatch() override { copies_->Raise(); }
  void AfterHandOver() override { ++hand_overs; }

  std::size_t hand_overs = 0;

 private:
  contract::product::CopyRequest* copies_;
};

// On a render node, each film goes by swap and zero. The GPU sets its film to
// zero after each hand-over, so the host adds each pass of each pixel once.
TEST(ZoneStepsTest, CountsEachPassOnceAcrossHandOvers) {
  Product product(40);
  contract::product::CopyRequest copies;
  EveryStep schedule(copies);
  product.frame.copies = &copies;
  product.frame.partial_films = &schedule;
  contract::pass::ImageTileCounter passes(SampleCount(40));
  contract::film::HostFilm host;
  contract::pass::BatchLog log{base::quantity::BatchCount(4)};
  FakeGpu gpu(product);

  ASSERT_TRUE(RenderZones(gpu, product.frame, passes, host, log).has_value());

  EXPECT_EQ(schedule.hand_overs, 6U);
  EXPECT_EQ(gpu.cleared_after, (std::vector<std::size_t>{0, 1, 2, 3, 4, 5, 6}));
  EXPECT_EQ(CountsOf(host), std::vector<float>(kPixels, 40.0F));
}

// A GPU that fails in the middle of a zone keeps none of it but what the host
// has a copy of. The passes it loses go back to the feed, and a second GPU
// renders them. Every pass of every pixel then counts once, in the films of
// the two.
TEST(ZoneStepsTest, AnotherGpuRendersThePassesOfOneThatFails) {
  Product product(48);
  contract::product::CopyRequest copies;
  product.frame.copies = &copies;
  TakingBackFeed feed({{.zone = kFirstZone, .passes = Passes(0, 48)},
                       {.zone = kSecondZone, .passes = Passes(0, 48)}});
  contract::pass::ImageTileCounter passes(SampleCount(48), feed);
  contract::pass::BatchLog log{base::quantity::BatchCount(4)};

  contract::film::HostFilm failed_host;
  FakeGpu failing(product);
  failing.copies = &copies;
  failing.copy_at = 0;
  failing.fail_at = 2;
  EXPECT_FALSE(RenderZones(failing, product.frame, passes, failed_host, log)
                   .has_value());

  contract::film::HostFilm host;
  FakeGpu second(product);
  ASSERT_TRUE(
      RenderZones(second, product.frame, passes, host, log).has_value());

  EXPECT_EQ(HeldBy(failed_host).In(kFirstZone), (PassCount(16)));
  EXPECT_EQ(HeldBy(failed_host).In(kSecondZone), PassCount(0));
  EXPECT_EQ(HeldBy(host).In(kFirstZone), (PassCount(32)));
  EXPECT_EQ(HeldBy(host).In(kSecondZone), (PassCount(48)));
  std::vector<float> counts = CountsOf(failed_host);
  const std::vector<float> more = CountsOf(host);
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    counts.at(pixel) += more.at(pixel);
  }
  EXPECT_EQ(counts, std::vector<float>(kPixels, 48.0F));
}

// Once the counter stops, the GPU renders no step more. Its film goes to the
// host with the steps it rendered.
TEST(ZoneStepsTest, StopsAfterTheStepItRenders) {
  Product product(64);
  contract::pass::ImageTileCounter passes(SampleCount(64));
  contract::film::HostFilm host;
  contract::pass::BatchLog log{base::quantity::BatchCount(4)};
  class StoppingGpu final : public GpuSteps {
   public:
    StoppingGpu(FakeGpu& inner, contract::pass::ImageTileCounter& passes)
        : inner_(&inner), passes_(&passes) {}
    std::expected<RenderedStep, base::core::Error> RenderStep(
        const TakenZone& step) override {
      passes_->Stop();
      return inner_->RenderStep(step);
    }
    std::expected<void, base::core::Error> CopyFilm(
        std::span<float> into) override {
      return inner_->CopyFilm(into);
    }
    std::expected<void, base::core::Error> ClearFilm() override {
      return inner_->ClearFilm();
    }

   private:
    FakeGpu* inner_;
    contract::pass::ImageTileCounter* passes_;
  };
  FakeGpu gpu(product);
  StoppingGpu stopping(gpu, passes);

  ASSERT_TRUE(
      RenderZones(stopping, product.frame, passes, host, log).has_value());

  EXPECT_EQ(gpu.steps.size(), 1U);
  EXPECT_EQ(HeldBy(host).In(kFirstZone), (PassCount(16)));
}

}  // namespace
}  // namespace umbra::device::gpu::internal
