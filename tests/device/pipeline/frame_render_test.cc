// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of FramePipeline, which renders every product of a frame on every
// device at once (include/umbra/device/pipeline/frame_render.h). Each device
// goes on to the next product as soon as it finds no image tile left in its
// own. So the devices spread over the products, and the tests check that
// nothing is lost or counted twice on the way.
//
// The main property is that every image tile of every product reaches the
// product's films exactly once, whichever device renders it. So each image is
// the mean of all its samples, as if every device had stayed on one product.
// The other properties:
//
// 1. A device goes on while another device still renders the product before. So
//    the tail of a product leaves no device idle.
// 2. The products finish in their order.
// 3. The host can wait for every device's commit of the frame.
// 4. A device that the frame does not fit sits out the rest of the run.
// 5. A frame is added only once the frame before is finished.
// 6. A device that fails halts the render. The pipeline starts no product that
//    no device has started.
// 7. A GPU that fails as it renders sits out the rest of the run instead, while
//    another device renders the frame. It decides once every device's commit
//    of the frame is counted. Its image tiles go back to its feed, and the
//    other devices render them.
// 8. The process's wait sampler runs its thread while the pipeline lives.
//
// How a test sees which image tiles were merged. A product here is a row of n
// image tiles, each of one pass. The devices render no image. Image tile s of a
// product writes the number s into the film's one value. So a film holds the
// mean of the numbers of the image tiles that its device rendered. When each of
// the image tiles 0 to n − 1 is merged once, the merged value is the mean of
// those numbers. For 7 image tiles, it is (0 + 1 + 2 + 3 + 4 + 5 + 6) / 7 = 3.
// For n image tiles:
//
//   (0 + 1 + … + (n − 1)) / n = (n − 1) / 2
//
// A missing or doubled image tile usually moves that mean. The tests also
// compare the zones of the image tiles merged, and their number, which catch
// any such image tile.
//
// A test that needs the threads in one order makes a device wait for a Signal
// inside its render or its commit.
//
// A zone of image tiles is written [first, end), where `end` is the image tile
// after the last.

#include "umbra/device/pipeline/frame_render.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "diagnostics_capture.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/backend/guiding/field_arrays.h"

namespace umbra::device::pipeline {
namespace {

using base::quantity::ImageTileCount;
using base::quantity::ImageTileIndex;
using base::quantity::ImageTilePassTotal;
using base::quantity::PassIndex;
using base::quantity::SampleCount;

// The one pass of every image tile of the tests.
constexpr contract::film::PassBatch kOnePass{.first = PassIndex(0),
                                             .end = PassIndex(1)};

// The image tiles from `first` up to, and not including, `end`.
contract::product::Zone TilesOf(std::uint32_t first, std::uint32_t end) {
  return {.first = ImageTileIndex(first), .end = ImageTileIndex(end)};
}

// The image tiles from `first` up to, and not including, `end`, with their
// one pass, as a zone that a feed hands out.
contract::pass::TakenZone ZoneOf(std::uint32_t first, std::uint32_t end) {
  return {.zone = TilesOf(first, end), .passes = kOnePass};
}

// The image tiles from `first` up to, and not including, `end`, with their
// one pass, as the passes that a film holds.
contract::film::ZonePasses ZonePassesOf(std::uint32_t first,
                                        std::uint32_t end) {
  return contract::film::ZonePasses(TilesOf(first, end), kOnePass.size());
}

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// How long a test waits for another thread before it gives up. It is long
// enough never to fail a correct render. It is short enough that a wrong
// render fails rather than hangs.
constexpr std::chrono::seconds kPatience{10};

// A zone's first image tile and end, in a form a test can compare.
using Range = std::pair<std::uint32_t, std::uint32_t>;

// A flag one thread raises and another waits for.
class Signal {
 public:
  // Raises the flag, and wakes every thread that waits.
  void Raise() {
    {
      const std::scoped_lock lock(mutex_);
      state_ = State::kRaised;
    }
    raised_.notify_all();
  }

  // Waits until the flag is raised, at most kPatience. Returns whether the
  // flag was raised in time.
  bool IsRaisedInTime() {
    std::unique_lock lock(mutex_);
    return raised_.wait_for(lock, kPatience,
                            [this] { return state_ == State::kRaised; });
  }

 private:
  // Whether the flag is raised.
  enum class State : std::uint8_t { kLowered, kRaised };

  std::mutex mutex_;
  std::condition_variable raised_;
  State state_ = State::kLowered;
};

// What a device's render calls after each zone. It gets the zone and the
// product's frame parameters, which tell the products apart.
using ZoneHook = std::function<void(const contract::product::FrameParameters&,
                                    const contract::pass::TakenZone&)>;

// Returns the layout of the device films: one pixel, its count, then its
// one value.
contract::film::FilmLayout OnePixel() {
  contract::film::FilmLayout layout;
  layout.storage.at(0) = {.offset = contract::film::FilmFloatIndex(1),
                          .channels = base::quantity::ChannelCount(1)};
  layout.count = contract::film::PlaneCount(1);
  layout.pixels = base::quantity::PixelCount(1);
  layout.floats = contract::film::FilmFloatCount(2);
  return layout;
}

// A device that does nothing before it waits for its feed.
class NoIdle final : public contract::pass::FeedIdle {
 public:
  void BeforeWait() override {}
};

// A device that renders each image tile s as the value s, into a film of one
// value. It takes zones of a fixed number of image tiles. It can call a hook as
// each render starts, and after each zone. It can fail in two ways:
// - before it takes an image tile, on the product given to Fail;
// - as it renders, as a GPU does, after the number of zones given to
//   FailAfter. It then tells its counter every image tile it took, since it
//   writes its film only after its last zone.
class PassDevice final : public Device {
 public:
  PassDevice(std::string name, std::uint32_t zone)
      : name_(std::move(name)), zone_(zone) {}

  [[nodiscard]] std::string_view name() const UMBRA_LIFETIMEBOUND override {
    return name_;
  }

  [[nodiscard]] bool CanSitOut() const override {
    if (asked_ != nullptr) {
      asked_->Raise();
    }
    return sits_out_ == SitsOut::kYes;
  }

  [[nodiscard]] std::expected<void, Error> Commit(
      const contract::prim::ChangeSet& /*changes*/) override {
    calls_.emplace_back("commit");
    return {};
  }

  [[nodiscard]] std::expected<void, Error> Guide(
      const render::backend::guiding::FieldArrays* UMBRA_NULLABLE /*field*/)
      override {
    calls_.emplace_back("guide");
    return {};
  }

  [[nodiscard]] std::expected<void, Error> Render(
      const contract::product::FrameParameters& frame,
      contract::pass::ImageTileCounter& passes, contract::film::HostFilm& film,
      contract::pass::BatchLog& batches) override {
    calls_.emplace_back("render");
    if (before_ != nullptr) {
      before_(frame, {});
    }
    if (&frame == fails_) {
      return std::unexpected(Error(ErrorCode::kInternal, "out of memory"));
    }
    const contract::product::Zone image =
        contract::product::WholeImageOf(frame.image.window);
    const contract::pass::ZoneLimit limit{.image_tiles = ImageTileCount(zone_)};
    NoIdle idle;
    contract::film::ZonePasses held;
    double sum = 0.0;
    for (contract::pass::TakenZone zone = passes.TakeZone(image, limit, idle);
         !zone.IsEmpty(); zone = passes.TakeZone(image, limit, idle)) {
      const ImageTilePassTotal rendered = ImageTilePasses(held);
      if (fails_after_.has_value() &&
          rendered >=
              ImageTilePassTotal(std::uint64_t{*fails_after_} * zone_)) {
        contract::film::ZonePasses taken = held;
        taken.Add(zone.zone, zone.passes.size());
        passes.Lose({.passes = taken, .finished = rendered});
        return std::unexpected(
            failure_ == ErrorCode::kResourceExhausted
                ? Error(failure_, "out of memory")
                : Error(failure_, "an illegal memory access"));
      }
      held.Add(zone.zone, zone.passes.size());
      batches.Record({.first = zone.passes.first,
                      .passes = zone.passes.size(),
                      .time = {}});
      for (ImageTileIndex tile = zone.zone.first; tile < zone.zone.end;
           ++tile) {
        sum += tile.Value();
      }
      if (after_ != nullptr) {
        after_(frame, zone);
      }
    }
    const ImageTilePassTotal rendered = ImageTilePasses(held);
    if (rendered == ImageTilePassTotal()) {
      return {};
    }
    const auto count = static_cast<float>(rendered.Value());
    const auto mean = static_cast<float>(sum / static_cast<double>(count));
    return film.Write(OnePixel(), held, [count, mean](std::span<float> into) {
      into.front() = count;
      into.back() = mean;
      return std::expected<void, Error>();
    });
  }

  // The device's calls of Commit, Guide and Render, in order. Only the
  // device's thread makes them, so the test reads them once the frame is
  // finished.
  [[nodiscard]] const std::vector<std::string>& calls() const { return calls_; }
  // Calls `hook` as each render starts, with an empty zone.
  void BeforeEachRender(ZoneHook hook) { before_ = std::move(hook); }
  // Calls `hook` after each zone the device renders.
  void AfterEachZone(ZoneHook hook) { after_ = std::move(hook); }
  // Fails the render of the product of `frame`.
  void Fail(const contract::product::FrameParameters& frame) {
    fails_ = &frame;
  }
  // Whether the device can sit out the rest of the run when its render fails
  // (Device::CanSitOut).
  enum class SitsOut : std::uint8_t { kNo, kYes };
  // Fails as it renders, as a GPU does: each render fails with `failure` after
  // `zones` zones of the product. `sits_out` says what CanSitOut returns.
  void FailAfter(std::uint32_t zones, SitsOut sits_out,
                 ErrorCode failure = ErrorCode::kUnavailable) {
    fails_after_ = zones;
    sits_out_ = sits_out;
    failure_ = failure;
  }
  // Raises `asked` as the pipeline asks whether the device can sit out, after
  // its render failed. `asked` outlives the device.
  void RaiseOnCanSitOut(Signal& asked) { asked_ = &asked; }

 private:
  std::string name_;
  std::uint32_t zone_;
  std::optional<std::uint32_t> fails_after_;
  SitsOut sits_out_ = SitsOut::kNo;
  ErrorCode failure_ = ErrorCode::kUnavailable;
  ZoneHook before_;
  ZoneHook after_;
  const contract::product::FrameParameters* UMBRA_NULLABLE fails_ = nullptr;
  Signal* UMBRA_NULLABLE asked_ = nullptr;
  std::vector<std::string> calls_;
};

// One product of the frame and everything its devices render into.
struct Product {
  // A product of a row of `image_tiles` image tiles, each of one pass,
  // rendered by `devices` devices.
  Product(std::uint32_t image_tiles, std::size_t devices)
      : counter(SampleCount{1}), films(devices), runs(devices) {
    frame.samples_per_pixel = SampleCount{1};
    frame.image.window = {.first = {0, 0},
                          .end = {static_cast<std::int32_t>(image_tiles) *
                                      contract::product::kImageTileSize.x(),
                                  1}};
  }

  contract::pass::ImageTileCounter counter;
  // The device films.
  std::vector<contract::film::HostFilm> films;
  std::vector<DeviceRun> runs;
  contract::product::FrameParameters frame;

  // Returns what the pipeline reads of the product.
  [[nodiscard]] ProductRender Render() {
    return {
        .frame = &frame,
        .passes = &counter,
        .films = films,
        .runs = runs,
    };
  }
};

// Returns the products of a frame, of these numbers of image tiles, on
// `devices` devices. A deque holds them, since a product never moves.
std::deque<Product> ProductsOf(std::initializer_list<std::uint32_t> image_tiles,
                               std::size_t devices) {
  std::deque<Product> products;
  for (const std::uint32_t count : image_tiles) {
    products.emplace_back(count, devices);
  }
  return products;
}

// Returns the renders of `products`, for FramePipeline::Add.
std::vector<ProductRender> RendersOf(std::deque<Product>& products) {
  std::vector<ProductRender> renders;
  renders.reserve(products.size());
  for (Product& product : products) {
    renders.push_back(product.Render());
  }
  return renders;
}

// Renders `products` on `devices` as the only frame of a pipeline, and
// tells `events`. Returns once every product is finished, with what
// FramePipeline::Finish returns.
[[nodiscard]] std::expected<void, Error> RenderFrame(
    std::span<Device* const> devices, std::span<const ProductRender> products,
    ProductEvents& events) {
  FramePipeline pipeline(devices);
  pipeline.Add(products, events);
  return pipeline.Finish();
}

// Records the events, in the order the pipeline sends them.
class RecordedEvents final : public ProductEvents {
 public:
  explicit RecordedEvents(std::size_t products)
      : ends_(products, std::nullopt) {}

  // Commits an empty change set to `device`, in place of the frame's.
  [[nodiscard]] std::expected<void, Error> Commit(Device& device) override {
    if (held_ != nullptr && device.name() == holds_) {
      static_cast<void>(held_->IsRaisedInTime());
    }
    if (auto committed = device.Commit(contract::prim::ChangeSet{});
        !committed.has_value()) {
      return committed;
    }
    {
      const std::scoped_lock lock(mutex_);
      committed_.emplace_back(device.name());
    }
    committed_one_.notify_all();
    if (device.name() == fails_) {
      return std::unexpected(Error(ErrorCode::kInternal, "no memory left"));
    }
    if (device.name() == sits_out_) {
      return std::unexpected(
          Error(ErrorCode::kResourceExhausted, "the frame does not fit"));
    }
    return {};
  }
  // Hands `device` no field, once the guide held for it is released. Fails
  // the guide of the device that FailGuideOf names.
  [[nodiscard]] std::expected<void, Error> Guide(Device& device) override {
    if (guide_held_ != nullptr && device.name() == guide_holds_) {
      static_cast<void>(guide_held_->IsRaisedInTime());
    }
    if (device.name() == guide_awaits_halt_) {
      static_cast<void>(halted_.IsRaisedInTime());
    }
    if (device.name() == guide_fails_) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable, "the learning phase failed"));
    }
    return device.Guide(nullptr);
  }
  void SitsOut(Device& device) override {
    const std::scoped_lock lock(mutex_);
    sat_out_.emplace_back(device.name());
  }
  void Started(base::quantity::ProductIndex product) override {
    const std::scoped_lock lock(mutex_);
    started_.push_back(product.Position());
  }
  void Oldest(base::quantity::ProductIndex product) override {
    oldest_.push_back(product.Position());
  }
  void Finished(base::quantity::ProductIndex product, ProductEnd end,
                std::chrono::steady_clock::time_point /*returned*/) override {
    finished_.push_back(product.Position());
    ends_.at(product.Position()) = end;
  }

  [[nodiscard]] std::vector<std::size_t> started() {
    const std::scoped_lock lock(mutex_);
    return started_;
  }
  // The names of the devices that committed the frame, in commit order.
  [[nodiscard]] std::vector<std::string> committed() {
    const std::scoped_lock lock(mutex_);
    return committed_;
  }
  // The names of the devices that sat the frame out without a commit, as
  // devices that failed as they rendered an earlier frame.
  [[nodiscard]] std::vector<std::string> sat_out() {
    const std::scoped_lock lock(mutex_);
    return sat_out_;
  }
  // Waits until the device named `name` commits the frame, at most
  // kPatience. Returns whether it committed in time.
  [[nodiscard]] bool HasCommittedInTime(std::string_view name) {
    std::unique_lock lock(mutex_);
    return committed_one_.wait_for(lock, kPatience, [&] {
      return std::ranges::find(committed_, name) != committed_.end();
    });
  }
  // Fails the commit of the device named `name`.
  void FailCommitOf(std::string name) { fails_ = std::move(name); }
  // Makes the frame not fit the device named `name`.
  void SitOut(std::string name) { sits_out_ = std::move(name); }
  // Holds the commit of the device named `name` until `release` is raised.
  // `release` outlives the events.
  void HoldCommitOf(std::string name, Signal& release) {
    holds_ = std::move(name);
    held_ = &release;
  }
  // Holds the guiding field of the device named `name` until `release` is
  // raised. `release` outlives the events.
  void HoldGuideOf(std::string name, Signal& release) {
    guide_holds_ = std::move(name);
    guide_held_ = &release;
  }
  // Fails the guide of the device named `name`.
  void FailGuideOf(std::string name) { guide_fails_ = std::move(name); }
  // Holds the guide of the device named `name` until the render halts.
  void HoldGuideUntilHalted(std::string name) {
    guide_awaits_halt_ = std::move(name);
  }
  void Halted() override { halted_.Raise(); }
  // Whether the render halted, at most kPatience from now.
  [[nodiscard]] bool HasHaltedInTime() { return halted_.IsRaisedInTime(); }
  [[nodiscard]] const std::vector<std::size_t>& oldest() const {
    return oldest_;
  }
  [[nodiscard]] const std::vector<std::size_t>& finished() const {
    return finished_;
  }
  [[nodiscard]] std::optional<ProductEnd> end(std::size_t index) const {
    return ends_.at(index);
  }

 private:
  std::mutex mutex_;
  // Wakes the threads that wait for a device's commit.
  std::condition_variable committed_one_;
  std::vector<std::string> committed_;
  std::vector<std::string> sat_out_;
  std::string fails_;
  std::string sits_out_;
  std::string holds_;
  Signal* held_ = nullptr;
  std::string guide_holds_;
  Signal* guide_held_ = nullptr;
  std::string guide_fails_;
  std::string guide_awaits_halt_;
  Signal halted_;
  std::vector<std::size_t> started_;
  std::vector<std::size_t> oldest_;
  std::vector<std::size_t> finished_;
  std::vector<std::optional<ProductEnd>> ends_;
};

// The result of the merge of a product's device films.
struct Merged {
  // The merged value: the mean of the numbers of the image tiles merged.
  float value = 0.0F;
  // The image tiles merged, with their passes, as one set.
  contract::film::ZonePasses zones;
  // The passes of image tiles of every film added up. The sum equals the
  // passes of image tiles in `zones` only when no image tile is in two
  // films.
  ImageTilePassTotal passes;
};

// Merges `product`'s films through TakeFilms, as the render does.
Merged Take(Product& product) {
  Merged merged;
  for (const contract::film::HostFilm& film : product.films) {
    film.Read([&merged](const contract::film::FilmView& view) {
      merged.passes += view.passes;
    });
  }
  float count = 0.0F;
  const std::array<contract::product::FilmVar, 1> vars{
      contract::product::FilmVar{
          .source = contract::product::VarSource::kColor,
          .pixels = std::span(&merged.value, 1),
          .channels = base::quantity::ChannelCount(1),
      },
  };
  contract::film::TakeFilms(product.films, OnePixel(),
                            {.counts = std::span(&count, 1), .vars = vars},
                            &merged.zones);
  return merged;
}

// Expects that `product`, of `image_tiles` image tiles, merged each image tile
// once. Takes the product's films.
void ExpectEveryImageTileOnce(Product& product, std::uint32_t image_tiles) {
  const Merged merged = Take(product);
  EXPECT_EQ(merged.zones, ZonePassesOf(0, image_tiles));
  EXPECT_EQ(merged.passes, ImageTilePassTotal(image_tiles));
  // The mean of 0 to n − 1.
  EXPECT_NEAR(merged.value, (static_cast<float>(image_tiles) - 1.0F) / 2.0F,
              1e-4F);
}

// Every image tile of every product merges exactly once, whichever device
// renders it. Three devices of zones of 1, 2 and 5 image tiles render four
// products of 7, 64, 1 and 33 image tiles. The products finish in their
// order.
TEST(FramePipelineTest, MergesEveryImageTileOfEveryProductExactlyOnce) {
  PassDevice cpu0("cpu0", 1);
  PassDevice cpu1("cpu1", 2);
  PassDevice gpu0("gpu0", 5);
  const std::array<Device*, 3> devices{&cpu0, &cpu1, &gpu0};
  std::deque<Product> products = ProductsOf({7, 64, 1, 33}, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());

  const auto rendered = RenderFrame(devices, renders, events);

  ASSERT_TRUE(rendered.has_value());
  ExpectEveryImageTileOnce(products.at(0), 7);
  ExpectEveryImageTileOnce(products.at(1), 64);
  ExpectEveryImageTileOnce(products.at(2), 1);
  ExpectEveryImageTileOnce(products.at(3), 33);
  EXPECT_EQ(events.finished(), (std::vector<std::size_t>{0, 1, 2, 3}));
  EXPECT_EQ(events.oldest(), (std::vector<std::size_t>{0, 1, 2, 3}));
  for (std::size_t index = 0; index < products.size(); ++index) {
    EXPECT_EQ(events.end(index), ProductEnd::kRendered);
  }
}

// A device starts the next product while another device finishes the one
// before. The slow device holds a zone of product 0 until the fast device
// starts product 1. If every device stayed on one product at a time, the
// fast device would wait for the slow one. Neither would ever go on.
TEST(FramePipelineTest, ADeviceStartsTheNextProductWhileAnotherFinishesOne) {
  PassDevice slow("cpu0", 1);
  PassDevice fast("gpu0", 1);
  const std::array<Device*, 2> devices{&slow, &fast};
  std::deque<Product> products = ProductsOf({4, 8}, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());
  Signal slow_holds_a_zone;
  Signal fast_started_the_next;
  std::atomic<bool> overlapped{false};
  const contract::product::FrameParameters& first = products.at(0).frame;
  const contract::product::FrameParameters& second = products.at(1).frame;
  std::atomic<bool> held{false};
  slow.AfterEachZone([&](const contract::product::FrameParameters& frame,
                         const contract::pass::TakenZone& /*zone*/) {
    if (&frame == &first && !held.exchange(true)) {
      slow_holds_a_zone.Raise();
      overlapped = fast_started_the_next.IsRaisedInTime();
    }
  });
  fast.BeforeEachRender([&](const contract::product::FrameParameters& frame,
                            const contract::pass::TakenZone& /*zone*/) {
    if (&frame == &first) {
      static_cast<void>(slow_holds_a_zone.IsRaisedInTime());
    } else if (&frame == &second) {
      fast_started_the_next.Raise();
    }
  });

  const auto rendered = RenderFrame(devices, renders, events);

  ASSERT_TRUE(rendered.has_value());
  EXPECT_TRUE(overlapped);
  ExpectEveryImageTileOnce(products.at(0), 4);
  ExpectEveryImageTileOnce(products.at(1), 8);
}

// The feeds of a render node's products. The test hands zones to them and
// ends them. They act as the feeds of include/umbra/contract/pass/zone_feed.h
// do:
// - A device whose feed holds nothing leaves the feed for now, while
//   another feed holds work.
// - Otherwise the device waits in its feed, until the feed gets a zone or
//   ends.
class ScriptedFeeds {
 public:
  // The feed of the `index`th product.
  class Feed final : public contract::pass::PassFeed {
   public:
    Feed(ScriptedFeeds& feeds, std::size_t index)
        : feeds_(&feeds), index_(index) {}

    [[nodiscard]] contract::pass::TakenZone TakeZone(
        contract::product::Zone /*image*/,
        const contract::pass::ZoneLimit& limit,
        contract::pass::FeedIdle& /*idle*/) override {
      return feeds_->Take(index_, limit);
    }
    [[nodiscard]] bool IsOver() const override {
      return feeds_->IsOver(index_);
    }
    [[nodiscard]] ImageTilePassTotal WorkAtHand() const override {
      return feeds_->WorkAtHand(index_);
    }
    [[nodiscard]] bool CanTakeBack() const override { return true; }
    void Lost(const contract::film::LostPasses& lost) override {
      feeds_->TakeBack(index_, lost);
    }

   private:
    ScriptedFeeds* feeds_;
    std::size_t index_;
  };

  explicit ScriptedFeeds(std::size_t products) : held_(products) {
    for (std::size_t index = 0; index < products; ++index) {
      feeds_.push_back(std::make_unique<Feed>(*this, index));
    }
  }

  // Returns the `index`th product's feed.
  [[nodiscard]] Feed& feed(std::size_t index) { return *feeds_.at(index); }

  // Hands `taken` to the `index`th product's feed.
  void Give(std::size_t index, const contract::pass::TakenZone& taken) {
    {
      const std::scoped_lock lock(mutex_);
      held_.at(index).push_back(taken);
    }
    changed_.notify_all();
  }

  // The passes the feeds took back, and the passes of them the devices had
  // finished, in the order they came.
  [[nodiscard]] std::vector<contract::film::LostPasses> lost() {
    const std::scoped_lock lock(mutex_);
    return lost_;
  }

  // Waits until a device has lost passes, at most kPatience. Returns
  // whether one has in time.
  [[nodiscard]] bool HasLostInTime() { return took_back_.IsRaisedInTime(); }

  // Ends every feed. No more zones come.
  void End() {
    {
      const std::scoped_lock lock(mutex_);
      ended_ = true;
    }
    changed_.notify_all();
  }

 private:
  // Hands the passes of `lost` out again from the `index`th product's feed,
  // as the coordinator node of a render node does. The image tiles of the
  // products have one pass, so the lost passes of an image tile are its
  // first ones.
  void TakeBack(std::size_t index, const contract::film::LostPasses& lost) {
    {
      const std::scoped_lock lock(mutex_);
      lost_.push_back(lost);
      for (const contract::film::ZoneCount& zone : lost.passes.zones()) {
        held_.at(index).push_back(
            {.zone = zone.zone,
             .passes = {.first = PassIndex(0),
                        .end = PassIndex(0) + zone.passes}});
      }
    }
    changed_.notify_all();
    took_back_.Raise();
  }

  contract::pass::TakenZone Take(std::size_t index,
                                 const contract::pass::ZoneLimit& limit) {
    std::unique_lock lock(mutex_);
    while (true) {
      std::deque<contract::pass::TakenZone>& held = held_.at(index);
      if (!held.empty()) {
        contract::pass::TakenZone& front = held.front();
        const ImageTileCount size =
            limit.Of(front.zone.size(), front.passes.size());
        const contract::pass::TakenZone zone{
            .zone = {.first = front.zone.first, .end = front.zone.first + size},
            .passes = front.passes,
        };
        front.zone.first = zone.zone.end;
        if (front.zone.IsEmpty()) {
          held.pop_front();
        }
        return zone;
      }
      if (ended_ || std::ranges::any_of(held_, [](const auto& other) {
            return !other.empty();
          })) {
        return {};
      }
      changed_.wait(lock);
    }
  }
  bool IsOver(std::size_t index) const {
    const std::scoped_lock lock(mutex_);
    return ended_ && held_.at(index).empty();
  }
  ImageTilePassTotal WorkAtHand(std::size_t index) const {
    const std::scoped_lock lock(mutex_);
    ImageTilePassTotal work;
    for (const contract::pass::TakenZone& taken : held_.at(index)) {
      work += taken.ImageTilePasses();
    }
    return work;
  }

  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::vector<std::deque<contract::pass::TakenZone>> held_;
  bool ended_ = false;
  std::vector<contract::film::LostPasses> lost_;
  Signal took_back_;
  std::vector<std::unique_ptr<Feed>> feeds_;
};

// The products of one frame, each fed by a feed of `feeds`, as on a render
// node. A deque holds them, since a product never moves.
struct FedProducts {
  // Products of these numbers of image tiles, of `feeds`, on `devices`
  // devices.
  FedProducts(ScriptedFeeds& feeds,
              std::initializer_list<std::uint32_t> image_tiles,
              std::size_t devices) {
    std::size_t index = 0;
    for (const std::uint32_t count : image_tiles) {
      Product& product = products.emplace_back(count, devices);
      counters.emplace_back(SampleCount(1), feeds.feed(index));
      ++index;
      renders.push_back({.frame = &product.frame,
                         .passes = &counters.back(),
                         .films = product.films,
                         .runs = product.runs});
    }
  }

  std::deque<Product> products;
  std::deque<contract::pass::ImageTileCounter> counters;
  std::vector<ProductRender> renders;
};

// A device goes back to a product it left, for image tiles given later. On a
// render node, a device leaves a product whose feed holds nothing for a
// later product that holds image tiles. The first product then gets image
// tiles again, as when a lost render node's image tiles return. The device
// goes back to it. A product finishes only once its feed is over and every
// image tile it got is rendered.
TEST(FramePipelineTest,
     ADeviceGoesBackToAProductItLeftForImageTilesGivenLater) {
  PassDevice device("cpu0", 4);
  const std::array<Device*, 1> devices{&device};
  ScriptedFeeds feeds(2);
  std::array<contract::pass::ImageTileCounter, 2> counters{
      contract::pass::ImageTileCounter(SampleCount(1), feeds.feed(0)),
      contract::pass::ImageTileCounter(SampleCount(1), feeds.feed(1))};
  std::array<contract::product::FrameParameters, 2> frames;
  std::array<std::vector<contract::film::HostFilm>, 2> films{
      std::vector<contract::film::HostFilm>(1),
      std::vector<contract::film::HostFilm>(1)};
  std::array<std::vector<DeviceRun>, 2> runs{std::vector<DeviceRun>(1),
                                             std::vector<DeviceRun>(1)};
  std::vector<ProductRender> renders;
  for (std::size_t index = 0; index < 2; ++index) {
    renders.push_back({.frame = &frames.at(index),
                       .passes = &counters.at(index),
                       .films = films.at(index),
                       .runs = runs.at(index)});
  }
  std::mutex mutex;
  std::vector<std::pair<std::size_t, Range>> zones;
  std::array<Signal, 3> rendered;
  device.AfterEachZone([&](const contract::product::FrameParameters& frame,
                           const contract::pass::TakenZone& zone) {
    const std::size_t index = &frame == frames.data() ? 0 : 1;
    std::size_t count = 0;
    {
      const std::scoped_lock lock(mutex);
      zones.emplace_back(index,
                         Range{zone.zone.first.Value(), zone.zone.end.Value()});
      count = zones.size();
    }
    rendered.at(count - 1).Raise();
  });
  RecordedEvents events(2);
  FramePipeline pipeline(devices);
  feeds.Give(0, ZoneOf(0, 1));
  pipeline.Add(renders, events);

  EXPECT_TRUE(rendered.at(0).IsRaisedInTime());
  feeds.Give(1, ZoneOf(0, 2));
  EXPECT_TRUE(rendered.at(1).IsRaisedInTime());
  feeds.Give(0, ZoneOf(1, 2));
  const bool went_back = rendered.at(2).IsRaisedInTime();
  feeds.End();
  ASSERT_TRUE(pipeline.Finish().has_value());

  EXPECT_TRUE(went_back);
  EXPECT_EQ(zones, (std::vector<std::pair<std::size_t, Range>>{
                       {0, {0, 1}}, {1, {0, 2}}, {0, {1, 2}}}));
  EXPECT_EQ(events.finished(), (std::vector<std::size_t>{0, 1}));
}

// A failing device halts the frame, with an error that names the device.
// gpu0 fails product 1 once cpu0 has left product 0 too, so product 0 is
// whole. cpu0 waits in product 1 until the failure stops that product's
// counter. So cpu0 cannot reach product 2 first. Product 0 is rendered,
// product 1 failed, and product 2 not started.
TEST(FramePipelineTest, AFailingDeviceHaltsTheFrameWithItsErrorNamingIt) {
  PassDevice cpu0("cpu0", 2);
  PassDevice gpu0("gpu0", 4);
  const std::array<Device*, 2> devices{&cpu0, &gpu0};
  std::deque<Product> products = ProductsOf({16, 16, 16}, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());
  const contract::product::FrameParameters& second = products.at(1).frame;
  contract::pass::ImageTileCounter& second_passes = products.at(1).counter;
  gpu0.Fail(second);
  Signal cpu0_left_the_first;
  cpu0.BeforeEachRender([&](const contract::product::FrameParameters& frame,
                            const contract::pass::TakenZone& /*zone*/) {
    if (&frame == &second) {
      cpu0_left_the_first.Raise();
      const auto deadline = std::chrono::steady_clock::now() + kPatience;
      while (!second_passes.IsStopped() &&
             std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
      }
    }
  });
  gpu0.BeforeEachRender([&](const contract::product::FrameParameters& frame,
                            const contract::pass::TakenZone& /*zone*/) {
    if (&frame == &second) {
      static_cast<void>(cpu0_left_the_first.IsRaisedInTime());
    }
  });

  const auto rendered = RenderFrame(devices, renders, events);

  ASSERT_FALSE(rendered.has_value());
  EXPECT_EQ(rendered.error().code(), ErrorCode::kInternal);
  EXPECT_EQ(rendered.error().message(), "device gpu0: out of memory");
  EXPECT_EQ(events.end(0), ProductEnd::kRendered);
  ExpectEveryImageTileOnce(products.at(0), 16);
  // The halt leaves alone a product that every device has left. Once that
  // product finishes, its render, counter included, may be gone.
  EXPECT_FALSE(products.at(0).counter.IsStopped());
  EXPECT_EQ(events.end(1), ProductEnd::kFailed);
  EXPECT_EQ(events.end(2), ProductEnd::kNotStarted);
  EXPECT_EQ(events.finished(), (std::vector<std::size_t>{0, 1, 2}));
}

// Returns the frames of `frames`, each a list of products, of these
// numbers of image tiles, on `devices` devices.
std::deque<std::deque<Product>> FramesOf(
    std::initializer_list<std::initializer_list<std::uint32_t>> frames,
    std::size_t devices) {
  std::deque<std::deque<Product>> out;
  for (const std::initializer_list<std::uint32_t> image_tiles : frames) {
    out.push_back(ProductsOf(image_tiles, devices));
  }
  return out;
}

// Frames, with their renders and their events, for a pipeline.
struct Frames {
  // Makes frames of products of these numbers of image tiles, on `devices`
  // devices.
  Frames(
      std::initializer_list<std::initializer_list<std::uint32_t>> image_tiles,
      std::size_t devices)
      : products(FramesOf(image_tiles, devices)) {
    for (std::deque<Product>& frame : products) {
      renders.push_back(RendersOf(frame));
      events.emplace_back(frame.size());
    }
  }

  std::deque<std::deque<Product>> products;
  std::deque<std::vector<ProductRender>> renders;
  std::deque<RecordedEvents> events;

  // Adds the `index`th frame to `pipeline`.
  void Add(FramePipeline& pipeline, std::size_t index) {
    pipeline.Add(renders.at(index), events.at(index));
  }
};

// The passes of image tiles of `film`, a device's film of a product.
ImageTilePassTotal PassesOf(const contract::film::HostFilm& film) {
  ImageTilePassTotal passes;
  film.Read([&passes](const contract::film::FilmView& view) {
    passes = view.passes;
  });
  return passes;
}

// A GPU that fails as it renders sits out the rest of the run, and its
// image tiles go back to its feed. The other device renders them, and every
// image tile merges exactly once:
// 1. In frame 0, gpu0 renders image tiles [0, 4). It fails on [4, 8), and
//    loses both zones with its film. Its feed had heard of the first.
// 2. cpu0 waits for the loss before it renders. It then renders the 24
//    image tiles left and the 8 lost.
// 3. In frame 1, gpu0 commits nothing and renders nothing. cpu0 renders
//    every image tile.
TEST(FramePipelineTest, AGpuThatFailsAsItRendersSitsOutAndItsImageTilesGoBack) {
  PassDevice cpu0("cpu0", 2);
  PassDevice gpu0("gpu0", 4);
  gpu0.FailAfter(1, PassDevice::SitsOut::kYes);
  const std::array<Device*, 2> devices{&cpu0, &gpu0};
  std::array<ScriptedFeeds, 2> feeds{ScriptedFeeds(1), ScriptedFeeds(1)};
  FedProducts first(feeds.at(0), {32}, devices.size());
  FedProducts second(feeds.at(1), {16}, devices.size());
  RecordedEvents first_events(1);
  RecordedEvents second_events(1);
  cpu0.BeforeEachRender([&](const contract::product::FrameParameters& frame,
                            const contract::pass::TakenZone& /*zone*/) {
    if (&frame == &first.products.at(0).frame) {
      static_cast<void>(feeds.at(0).HasLostInTime());
    }
  });
  FramePipeline pipeline(devices);

  feeds.at(0).Give(0, ZoneOf(0, 32));
  pipeline.Add(first.renders, first_events);
  ASSERT_TRUE(feeds.at(0).HasLostInTime());
  feeds.at(0).End();
  const auto first_finished = pipeline.Finish();
  feeds.at(1).Give(0, ZoneOf(0, 16));
  feeds.at(1).End();
  pipeline.Add(second.renders, second_events);
  const auto second_finished = pipeline.Finish();

  ASSERT_TRUE(first_finished.has_value()) << first_finished.error().message();
  ASSERT_TRUE(second_finished.has_value()) << second_finished.error().message();
  const std::vector<contract::film::LostPasses> lost = feeds.at(0).lost();
  ASSERT_EQ(lost.size(), 1U);
  EXPECT_EQ(lost.front().passes, ZonePassesOf(0, 8));
  EXPECT_EQ(lost.front().finished, base::quantity::ImageTilePassTotal(4));
  EXPECT_EQ(first_events.end(0), ProductEnd::kRendered);
  EXPECT_EQ(PassesOf(first.products.at(0).films.at(1)), ImageTilePassTotal());
  ExpectEveryImageTileOnce(first.products.at(0), 32);
  EXPECT_EQ(second_events.committed(), (std::vector<std::string>{"cpu0"}));
  EXPECT_EQ(second_events.sat_out(), (std::vector<std::string>{"gpu0"}));
  EXPECT_EQ(PassesOf(second.products.at(0).films.at(1)), ImageTilePassTotal());
  ExpectEveryImageTileOnce(second.products.at(0), 16);
}

// A CPU device that fails as it renders halts the render, as a bug of
// umbra's does. Its image tiles still go back to its feed. gpu0 waits for that
// loss, so cpu0 holds a zone when it fails.
TEST(FramePipelineTest, ACpuThatFailsAsItRendersHaltsTheRender) {
  PassDevice cpu0("cpu0", 2);
  PassDevice gpu0("gpu0", 4);
  cpu0.FailAfter(1, PassDevice::SitsOut::kNo);
  const std::array<Device*, 2> devices{&cpu0, &gpu0};
  ScriptedFeeds feeds(1);
  FedProducts frame(feeds, {32}, devices.size());
  RecordedEvents events(1);
  gpu0.BeforeEachRender([&](const contract::product::FrameParameters& /*frame*/,
                            const contract::pass::TakenZone& /*zone*/) {
    static_cast<void>(feeds.HasLostInTime());
  });
  FramePipeline pipeline(devices);

  feeds.Give(0, ZoneOf(0, 32));
  pipeline.Add(frame.renders, events);
  ASSERT_TRUE(feeds.HasLostInTime());
  feeds.End();
  const auto finished = pipeline.Finish();

  ASSERT_FALSE(finished.has_value());
  EXPECT_EQ(finished.error().code(), ErrorCode::kUnavailable);
  EXPECT_EQ(finished.error().message(),
            "device cpu0: an illegal memory access");
  EXPECT_EQ(events.end(0), ProductEnd::kFailed);
  EXPECT_EQ(feeds.lost().front().passes, ZonePassesOf(0, 4));
}

// A GPU that runs out of memory as it renders halts the render, as any
// device does. Only another error of CUDA or OptiX makes it sit out. Its
// image tiles still go back to its feed.
TEST(FramePipelineTest, AGpuOutOfMemoryAsItRendersHaltsTheRender) {
  PassDevice cpu0("cpu0", 2);
  PassDevice gpu0("gpu0", 4);
  gpu0.FailAfter(1, PassDevice::SitsOut::kYes, ErrorCode::kResourceExhausted);
  const std::array<Device*, 2> devices{&cpu0, &gpu0};
  ScriptedFeeds feeds(1);
  FedProducts frame(feeds, {32}, devices.size());
  RecordedEvents events(1);
  cpu0.BeforeEachRender([&](const contract::product::FrameParameters& /*frame*/,
                            const contract::pass::TakenZone& /*zone*/) {
    static_cast<void>(feeds.HasLostInTime());
  });
  FramePipeline pipeline(devices);

  feeds.Give(0, ZoneOf(0, 32));
  pipeline.Add(frame.renders, events);
  ASSERT_TRUE(feeds.HasLostInTime());
  feeds.End();
  const auto finished = pipeline.Finish();

  ASSERT_FALSE(finished.has_value());
  EXPECT_EQ(finished.error().code(), ErrorCode::kResourceExhausted);
  EXPECT_EQ(finished.error().message(), "device gpu0: out of memory");
  EXPECT_EQ(events.end(0), ProductEnd::kFailed);
  EXPECT_EQ(feeds.lost().front().passes, ZonePassesOf(0, 8));
}

// A GPU that fails as it renders, with no other device left in the run,
// halts the render. So its render node leaves the run. cpu0 sits out from
// frame 0 on, because the frames are too large for it. gpu0 renders frame 0's
// 4 image tiles in one zone, then fails on its second zone of frame 1.
TEST(FramePipelineTest, AGpuThatFailsWithNoOtherDeviceLeftHaltsTheRender) {
  PassDevice cpu0("cpu0", 2);
  PassDevice gpu0("gpu0", 4);
  gpu0.FailAfter(1, PassDevice::SitsOut::kYes);
  const std::array<Device*, 2> devices{&cpu0, &gpu0};
  std::array<ScriptedFeeds, 2> feeds{ScriptedFeeds(1), ScriptedFeeds(1)};
  FedProducts first(feeds.at(0), {4}, devices.size());
  FedProducts second(feeds.at(1), {32}, devices.size());
  RecordedEvents first_events(1);
  RecordedEvents second_events(1);
  first_events.SitOut("cpu0");
  second_events.SitOut("cpu0");
  FramePipeline pipeline(devices);

  feeds.at(0).Give(0, ZoneOf(0, 4));
  feeds.at(0).End();
  pipeline.Add(first.renders, first_events);
  const auto first_finished = pipeline.Finish();
  feeds.at(1).Give(0, ZoneOf(0, 32));
  pipeline.Add(second.renders, second_events);
  ASSERT_TRUE(feeds.at(1).HasLostInTime());
  feeds.at(1).End();
  const auto second_finished = pipeline.Finish();

  ASSERT_TRUE(first_finished.has_value()) << first_finished.error().message();
  ExpectEveryImageTileOnce(first.products.at(0), 4);
  ASSERT_FALSE(second_finished.has_value());
  EXPECT_EQ(second_finished.error().message(),
            "device gpu0: an illegal memory access");
  EXPECT_EQ(second_events.end(0), ProductEnd::kFailed);
}

// A GPU that fails while another device still commits the frame waits for
// that commit before it decides to sit out. It sits out only when another
// device renders the frame. Here gpu0 fails on its first zone. cpu0's commit
// waits until the pipeline asks whether gpu0 can sit out, then runs out of
// memory. No device is left to render gpu0's image tiles, so the render halts
// with gpu0's error.
TEST(FramePipelineTest, AGpuThatFailsAwaitsTheCommitsBeforeItSitsOut) {
  PassDevice cpu0("cpu0", 2);
  PassDevice gpu0("gpu0", 4);
  gpu0.FailAfter(0, PassDevice::SitsOut::kYes);
  Signal asked;
  gpu0.RaiseOnCanSitOut(asked);
  const std::array<Device*, 2> devices{&cpu0, &gpu0};
  ScriptedFeeds feeds(1);
  FedProducts frame(feeds, {32}, devices.size());
  RecordedEvents events(1);
  events.HoldCommitOf("cpu0", asked);
  events.SitOut("cpu0");
  FramePipeline pipeline(devices);

  feeds.Give(0, ZoneOf(0, 32));
  pipeline.Add(frame.renders, events);
  ASSERT_TRUE(feeds.HasLostInTime());
  feeds.End();
  const auto finished = pipeline.Finish();

  ASSERT_FALSE(finished.has_value());
  EXPECT_EQ(finished.error().message(),
            "device gpu0: an illegal memory access");
  EXPECT_EQ(events.end(0), ProductEnd::kFailed);
}

// A GPU whose lost passes cannot go back halts the render. A counter of
// its own, as tests and benchmarks use, hands out no image tile twice. gpu0
// fails before it takes an image tile, and the render halts.
TEST(FramePipelineTest, AGpuWhosePassesCannotGoBackHaltsTheRender) {
  PassDevice cpu0("cpu0", 2);
  PassDevice gpu0("gpu0", 4);
  gpu0.FailAfter(1, PassDevice::SitsOut::kYes);
  const std::array<Device*, 2> devices{&cpu0, &gpu0};
  std::deque<Product> products = ProductsOf({16}, devices.size());
  gpu0.Fail(products.at(0).frame);
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());

  const auto rendered = RenderFrame(devices, renders, events);

  ASSERT_FALSE(rendered.has_value());
  EXPECT_EQ(rendered.error().message(), "device gpu0: out of memory");
}

// Every image tile of every product of every frame merges once. Each frame is
// added once the frame before is finished. The devices keep their threads
// from one frame to the next.
TEST(FramePipelineTest, MergesEveryImageTileOfEveryProductOfEveryFrameOnce) {
  PassDevice cpu0("cpu0", 1);
  PassDevice cpu1("cpu1", 2);
  PassDevice gpu0("gpu0", 5);
  const std::array<Device*, 3> devices{&cpu0, &cpu1, &gpu0};
  Frames frames({{7, 64}, {33, 1}, {16}}, devices.size());
  FramePipeline pipeline(devices);

  std::vector<std::expected<void, Error>> finished;
  for (std::size_t frame = 0; frame < frames.products.size(); ++frame) {
    frames.Add(pipeline, frame);
    finished.push_back(pipeline.Finish());
  }

  for (const std::expected<void, Error>& each : finished) {
    ASSERT_TRUE(each.has_value()) << each.error().message();
  }
  ExpectEveryImageTileOnce(frames.products.at(0).at(0), 7);
  ExpectEveryImageTileOnce(frames.products.at(0).at(1), 64);
  ExpectEveryImageTileOnce(frames.products.at(1).at(0), 33);
  ExpectEveryImageTileOnce(frames.products.at(1).at(1), 1);
  ExpectEveryImageTileOnce(frames.products.at(2).at(0), 16);
  EXPECT_EQ(frames.events.at(1).finished(), (std::vector<std::size_t>{0, 1}));
  EXPECT_EQ(frames.events.at(2).finished(), (std::vector<std::size_t>{0}));
}

// What a test waits to see of the wait sampler's thread.
enum class WantedThread : std::uint8_t { kRunning, kGone };

// Returns whether a thread of this process is named "wait sampler", by
// the threads' /proc/self/task/<tid>/comm. A thread names itself as it
// starts, so the function waits up to 10 s for `wanted`.
bool HasWaitSamplerThread(WantedThread wanted) {
  const std::chrono::steady_clock::time_point deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  for (;;) {
    bool found = false;
    std::error_code error;
    for (std::filesystem::directory_iterator entry("/proc/self/task", error),
         end;
         !error && entry != end; entry.increment(error)) {
      std::string comm;
      std::getline(std::ifstream(entry->path() / "comm"), comm);
      found = found || comm == "wait sampler";
    }
    if (found == (wanted == WantedThread::kRunning) ||
        std::chrono::steady_clock::now() >= deadline) {
      return found;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

// A render is sampled for as long as its pipeline lives. The sampler's
// thread runs under the pipeline, and is gone once the pipeline is: the
// sampler stops with the render.
TEST(FramePipelineTest, HasTheWaitSamplerSampleWhileItLives) {
  PassDevice cpu0("cpu0", 1);
  const std::array<Device*, 1> devices{&cpu0};
  EXPECT_FALSE(HasWaitSamplerThread(WantedThread::kGone));
  {
    const FramePipeline pipeline(devices);
    EXPECT_TRUE(HasWaitSamplerThread(WantedThread::kRunning));
  }
  EXPECT_FALSE(HasWaitSamplerThread(WantedThread::kGone));
}

// AwaitCommitted waits for the commit of the frame on every device. The
// change set that a frame's commit reads may change only after that. The
// test holds cpu0's commit, and AwaitCommitted waits until it is released.
TEST(FramePipelineTest, AwaitsTheCommitOfTheFrameOnEveryDevice) {
  PassDevice cpu0("cpu0", 1);
  PassDevice gpu0("gpu0", 1);
  const std::array<Device*, 2> devices{&cpu0, &gpu0};
  Frames frames({{4}}, devices.size());
  Signal released;
  frames.events.at(0).HoldCommitOf("cpu0", released);
  FramePipeline pipeline(devices);
  frames.Add(pipeline, 0);
  Signal awaited;
  const std::jthread awaiting([&] {
    pipeline.AwaitCommitted();
    awaited.Raise();
  });
  ASSERT_TRUE(frames.events.at(0).HasCommittedInTime("gpu0"));
  const std::vector<std::string> committed_before =
      frames.events.at(0).committed();

  released.Raise();

  EXPECT_TRUE(awaited.IsRaisedInTime());
  EXPECT_EQ(committed_before, (std::vector<std::string>{"gpu0"}));
  EXPECT_EQ(frames.events.at(0).committed(),
            (std::vector<std::string>{"gpu0", "cpu0"}));
  EXPECT_TRUE(pipeline.Finish().has_value());
}

// A device takes the frame's guiding field after its commit, and before it
// starts any product. The host does not wait for the field: AwaitCommitted
// returns while cpu0 still waits for its field, and no product has started
// then.
TEST(FramePipelineTest, HandsTheGuidingFieldAfterTheCommitBeforeAnyProduct) {
  PassDevice cpu0("cpu0", 1);
  const std::array<Device*, 1> devices{&cpu0};
  Frames frames({{4}}, devices.size());
  Signal released;
  frames.events.at(0).HoldGuideOf("cpu0", released);
  FramePipeline pipeline(devices);
  frames.Add(pipeline, 0);

  pipeline.AwaitCommitted();
  const std::vector<std::size_t> started_before = frames.events.at(0).started();
  released.Raise();

  EXPECT_TRUE(pipeline.Finish().has_value());
  EXPECT_TRUE(started_before.empty());
  EXPECT_EQ(cpu0.calls(),
            (std::vector<std::string>{"commit", "guide", "render"}));
}

// A guide that fails halts the render, as a failed commit does: the device
// renders no image tile, and the frame fails with the error, naming the
// device.
TEST(FramePipelineTest, AFailedGuideHaltsTheRenderWithItsError) {
  PassDevice cpu0("cpu0", 2);
  const std::array<Device*, 1> devices{&cpu0};
  Frames frames({{16}}, devices.size());
  frames.events.at(0).FailGuideOf("cpu0");
  FramePipeline pipeline(devices);
  frames.Add(pipeline, 0);

  const auto finished = pipeline.Finish();
  ASSERT_FALSE(finished.has_value());
  EXPECT_EQ(finished.error().message(),
            "device cpu0: the learning phase failed");
  EXPECT_TRUE(frames.events.at(0).started().empty());
}

// A guide that waits returns once the render halts. gpu0's commit fails
// while cpu0 waits in its guide: the events hear that the render halts, and
// the frame fails with gpu0's error rather than waiting for cpu0.
TEST(FramePipelineTest, AHaltReachesAGuideThatWaits) {
  PassDevice cpu0("cpu0", 2);
  PassDevice gpu0("gpu0", 2);
  const std::array<Device*, 2> devices{&cpu0, &gpu0};
  Frames frames({{16}}, devices.size());
  frames.events.at(0).HoldGuideUntilHalted("cpu0");
  frames.events.at(0).FailCommitOf("gpu0");
  FramePipeline pipeline(devices);
  frames.Add(pipeline, 0);

  const auto finished = pipeline.Finish();
  ASSERT_FALSE(finished.has_value());
  EXPECT_EQ(finished.error().message(), "device gpu0: no memory left");
  EXPECT_TRUE(frames.events.at(0).HasHaltedInTime());
}

// A device that the frame does not fit sits out the rest of the run, and
// halts nothing. The other device renders every image tile. At the next
// frame, gpu0 gets no commit: the events hear that it sits out, and cpu0
// renders every image tile again.
TEST(FramePipelineTest, ADeviceTheFrameDoesNotFitSitsOutTheRestOfTheRun) {
  PassDevice cpu0("cpu0", 2);
  PassDevice gpu0("gpu0", 2);
  const std::array<Device*, 2> devices{&cpu0, &gpu0};
  Frames frames({{16}, {16}}, devices.size());
  frames.events.at(0).SitOut("gpu0");
  FramePipeline pipeline(devices);

  frames.Add(pipeline, 0);
  const auto first = pipeline.Finish();
  frames.Add(pipeline, 1);
  const auto second = pipeline.Finish();

  ASSERT_TRUE(first.has_value()) << first.error().message();
  ASSERT_TRUE(second.has_value()) << second.error().message();
  ExpectEveryImageTileOnce(frames.products.at(0).at(0), 16);
  EXPECT_EQ(PassesOf(frames.products.at(0).at(0).films.at(1)),
            ImageTilePassTotal());
  EXPECT_EQ(frames.events.at(1).committed(),
            (std::vector<std::string>{"cpu0"}));
  EXPECT_EQ(frames.events.at(1).sat_out(), (std::vector<std::string>{"gpu0"}));
  EXPECT_EQ(gpu0.calls(), (std::vector<std::string>{"commit"}));
  ExpectEveryImageTileOnce(frames.products.at(1).at(0), 16);
}

// A failed commit halts the render, with an error that names the device.
// The first frame renders whole. gpu0's commit of the second frame fails,
// and the second frame fails with gpu0's error.
TEST(FramePipelineTest,
     AFailedCommitHaltsTheRenderWithItsErrorNamingTheDevice) {
  PassDevice cpu0("cpu0", 2);
  PassDevice gpu0("gpu0", 4);
  const std::array<Device*, 2> devices{&cpu0, &gpu0};
  Frames frames({{16}, {16}}, devices.size());
  frames.events.at(1).FailCommitOf("gpu0");
  FramePipeline pipeline(devices);

  frames.Add(pipeline, 0);
  const auto first = pipeline.Finish();
  frames.Add(pipeline, 1);
  const auto second = pipeline.Finish();

  ASSERT_TRUE(first.has_value());
  ExpectEveryImageTileOnce(frames.products.at(0).at(0), 16);
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().message(), "device gpu0: no memory left");
}

// A frame with no product finishes only once every device commits it. The
// devices still have to commit it: the next frame's change set holds only what
// changed since. The test holds cpu0's commit, and Finish waits until it is
// released.
TEST(FramePipelineTest, AFrameWithNoProductIsFinishedOnceEveryDeviceCommitted) {
  PassDevice cpu0("cpu0", 1);
  PassDevice gpu0("gpu0", 1);
  const std::array<Device*, 2> devices{&cpu0, &gpu0};
  Frames frames({std::initializer_list<std::uint32_t>{}}, devices.size());
  Signal released;
  frames.events.at(0).HoldCommitOf("cpu0", released);
  FramePipeline pipeline(devices);
  frames.Add(pipeline, 0);
  Signal finished;
  const std::jthread finishing([&] {
    EXPECT_TRUE(pipeline.Finish().has_value());
    finished.Raise();
  });
  ASSERT_TRUE(frames.events.at(0).HasCommittedInTime("gpu0"));
  const std::vector<std::string> committed_before =
      frames.events.at(0).committed();

  released.Raise();

  EXPECT_TRUE(finished.IsRaisedInTime());
  EXPECT_EQ(committed_before, (std::vector<std::string>{"gpu0"}));
  EXPECT_EQ(frames.events.at(0).committed(),
            (std::vector<std::string>{"gpu0", "cpu0"}));
}

// Adding a frame while another is not finished ends the process. No device may
// hold two frames, and the order in which the caller adds them is what ensures
// it. So a frame added too early is a bug of the caller's. The pipeline ends
// the process rather than let a device run a frame ahead.
TEST(FramePipelineDeathTest, AFrameAddedBeforeTheOneBeforeIsFinishedAborts) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  const std::array<Device*, 0> devices{};
  Frames frames({{4}, {4}}, devices.size());

  EXPECT_DEATH(
      {
        const base::diagnostic::testing::LogToStderr said;
        FramePipeline pipeline(devices);
        frames.Add(pipeline, 0);
        frames.Add(pipeline, 1);
      },
      "frame 1 added while frame 0 is not finished");
}

// A frame with no device still finishes every product. Two products
// finish as not started, and none becomes the oldest.
TEST(FramePipelineTest, FinishesEveryProductWithNoDevice) {
  const std::array<Device*, 0> devices{};
  std::deque<Product> products = ProductsOf({4, 4}, devices.size());
  const std::vector<ProductRender> renders = RendersOf(products);
  RecordedEvents events(products.size());

  const auto rendered = RenderFrame(devices, renders, events);

  ASSERT_TRUE(rendered.has_value());
  EXPECT_EQ(events.end(0), ProductEnd::kNotStarted);
  EXPECT_EQ(events.end(1), ProductEnd::kNotStarted);
  EXPECT_TRUE(events.oldest().empty());
}

// Finish fails when no frame was added. It returns kInternal.
TEST(FramePipelineTest, FailsToFinishWithNoFrameAdded) {
  const std::array<Device*, 0> devices{};
  FramePipeline pipeline(devices);

  const auto finished = pipeline.Finish();

  ASSERT_FALSE(finished.has_value());
  EXPECT_EQ(finished.error().code(), ErrorCode::kInternal);
}

}  // namespace
}  // namespace umbra::device::pipeline
