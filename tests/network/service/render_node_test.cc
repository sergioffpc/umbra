// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests a render node's service (include/umbra/network/service/render_node.h):
// when the render node asks for passes, when it sends its partial films, and
// how it joins and leaves a run. The test plays the coordinator node by hand,
// over a connection in memory, and steps the clock.
//
// Asking for passes. The render node asks while the passes at hand, received
// and not yet taken by a device, are fewer than its devices that fit the frame.
// It has one request on its way at most. So the test counts the requests as it
// hands out zones and as the device takes passes.
//
// Partial films. A partial film is due once both hold:
//
// - T has passed since the last partial film, where T comes from the last zone
//   received;
// - a pass has finished since.
//
// It is due sooner when a device waits for passes, or when the product ends.
// The render node sends it once the coordinator node grants it, and the
// coordinator node played here grants it at once. The stage's device renders
// each pass in a fixed time of the stepped clock. In most tests, it then waits
// for the partial film to go, as a device slower than the network would. So the
// test knows in advance which passes each partial film holds.
//
// Whole passes. Each sample differs from pass to pass. So if a film's means are
// exactly the means of its passes' samples, the film holds those passes, whole,
// and nothing else.

#include "umbra/network/service/render_node.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "in_memory_transport.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_hand_off.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::service {
namespace {

using ::umbra::base::quantity::PassCount;

using ::umbra::network::transport::MessageKind;
using ::umbra::network::transport::ReceiveStatus;

// A stage syncs a frame by the frame's index. A render node's id is no
// frame, and neither is a pass, nor a raw number.
template <typename Number>
concept SyncsFrame = requires(NodeStage& stage, Number number) {
  stage.SyncFrame(number, std::optional<base::quantity::TimeCode>());
};
static_assert(SyncsFrame<base::quantity::FrameIndex>);
static_assert(!SyncsFrame<base::identity::RenderNodeId>);
static_assert(!SyncsFrame<base::quantity::PassIndex>);
static_assert(!SyncsFrame<std::uint32_t>);

// The product frame of product number `product` of frame `frame`.
protocol::ProductFrame ProductFrameOf(std::uint32_t frame,
                                      std::uint32_t product) {
  return {
      .frame = base::quantity::FrameIndex(frame),
      .product = base::quantity::ProductIndex(product),
  };
}

// The batch of the passes from `first` up to, and not including, `end`.
contract::film::PassBatch BatchOf(std::uint32_t first, std::uint32_t end) {
  return {
      .first = base::quantity::PassIndex(first),
      .end = base::quantity::PassIndex(end),
  };
}

// How long the test waits for a message it expects.
constexpr std::chrono::seconds kPatience{20};
// How long the test waits to see that no message comes.
constexpr std::chrono::milliseconds kQuiet{300};

// A clock that moves only when the test, or the device of its stage,
// moves it.
class ManualClock {
 public:
  // Returns a Clock that reads this clock. This clock outlives the
  // Clock.
  [[nodiscard]] protocol::Clock AsClock() {
    return [this] {
      return std::chrono::steady_clock::time_point(
          std::chrono::milliseconds(now_.load()));
    };
  }

  // Moves the clock on by `step`.
  void Advance(std::chrono::milliseconds step) { now_ += step.count(); }

 private:
  // The milliseconds since the clock's epoch.
  std::atomic<std::int64_t> now_{0};
};

// What the stage's device waits on before it takes a pass. The gate is
// open at once, unless the test closes it.
class Gate {
 public:
  // A gate that is open from the start, or closed until Open, as `open`
  // says.
  explicit Gate(bool open) : open_(open) {}

  // Lets through every device that waits, or will wait.
  void Open() {
    {
      const std::scoped_lock lock(mutex_);
      open_ = true;
    }
    opened_.notify_all();
  }

  // Waits for the gate to open.
  void Wait() {
    std::unique_lock lock(mutex_);
    opened_.wait(lock, [this] { return open_; });
  }

 private:
  std::mutex mutex_;
  std::condition_variable opened_;
  bool open_;
};

// Returns the sample of `pass` at `value`, one of a film's floats. The
// sample differs from pass to pass, so a mean tells which passes it
// averages.
float SampleOf(std::uint32_t pass, std::size_t value) {
  return static_cast<float>((pass * 7U) % 13U) + static_cast<float>(value);
}

// The sizes of the partial film of the stage's one product. The film holds
// the counts of 2 pixels, then the means of a 2-channel color, 4 floats.
constexpr std::size_t kPixels = 2;
constexpr std::size_t kMeans = 4;
constexpr std::size_t kFloats = kPixels + kMeans;
// The image tiles of every zone: the one image tile of the stage's image. The
// render node names the passes of its films and losses in it.
constexpr contract::product::Zone kZone{
    .first = base::quantity::ImageTileIndex(0),
    .end = base::quantity::ImageTileIndex(1),
};

// The layout of that film.
contract::film::FilmLayout LayoutOfFilm() {
  contract::film::FilmLayout layout;
  layout.storage.at(0) = {
      .offset = contract::film::FilmFloatIndex(kPixels),
      .channels = base::quantity::ChannelCount(2),
      .source = contract::product::VarSource::kColor,
  };
  layout.count = contract::film::PlaneCount(1);
  layout.pixels = base::quantity::PixelCount(kPixels);
  layout.floats = contract::film::FilmFloatCount(kFloats);
  return layout;
}

// How the stage's one device renders its one product.
struct Rendering {
  // The product's samples per pixel.
  std::uint32_t samples = 10;
  // The passes of a step of the image tile.
  std::uint32_t batch = 1;
  // The time of the stepped clock each pass takes.
  std::chrono::milliseconds pass_time{400};
};

// What a frame of the stage's one product renders into:
//
// - the device's host film;
// - the render buffer that the partial films merge into;
// - the requests that ask the device to hand its film over.
//
// The stage makes it as the frame syncs, as the render delegate prepares a
// product's render pass.
struct ProductRender {
  ProductRender()
      : vars{contract::product::FilmVar{
            .source = contract::product::VarSource::kColor,
            .pixels = buffer,
            .channels = base::quantity::ChannelCount(2),
        }},
        partial(hosts, layout, tiles, vars, requests) {}

  contract::film::FilmLayout layout = LayoutOfFilm();
  // The image tiles of the film's two pixels: one image tile, that of kZone.
  contract::film::FilmImageTiles tiles{
      {.first = {0, 0}, .end = {static_cast<std::int32_t>(kPixels), 1}},
      contract::product::ImageTileOrder::kHilbert};
  std::vector<float> buffer = std::vector<float>(kMeans, 0.0F);
  std::array<contract::product::FilmVar, 1> vars;
  contract::product::CopyRequest requests;
  std::array<contract::film::HostFilm, 1> hosts;
  contract::pass::PartialFilms partial;
};

// How the stage's device behaves, besides what it renders, and what it
// counts.
struct DeviceWatch {
  // Whether the device hands its film over before it waits for passes, as
  // a real device does. Otherwise it hands its film over only after a
  // batch.
  std::atomic<bool> hands_over_waiting{false};
  // Whether the device waits for each partial film to go after a batch, as
  // a device slower than the network does. Otherwise it renders on
  // meanwhile.
  std::atomic<bool> waits_for_films{true};
  // How many times the device has been about to hand its film over before
  // a wait. The first time comes before its first pass.
  std::atomic<std::uint32_t> waits{0};
  // The gate that the hand-over before the `held_wait`th wait waits on, if
  // set. The device has then said that it waits for passes, but holds its
  // film.
  Gate* UMBRA_NULLABLE hand_over = nullptr;
  std::uint32_t held_wait = 0;
  // The batches after which the device fails, as a GPU that fails as it
  // renders does, if any. It then loses its film and the batch it took.
  // Another device of the render node renders on, in a film of its own.
  // The test sets it before the run starts.
  std::optional<std::uint32_t> fails_after;
  // The passes that the device has rendered so far.
  std::atomic<std::uint32_t> rendered{0};
  // Whether the stage is done with its product's partial films and render
  // buffer. The render delegate then frees them.
  std::atomic<bool> finished{false};
};

// A stage of one product, /Render/product, that fits every frame on each
// of `devices` devices. Its one device renders SampleOf into its film. Each
// pass takes its time of `clock`. The device hands its film over by swap
// and zero, as a render node's devices do.
class FakeStage final : public NodeStage {
 public:
  // The stage's one product, the first of each frame.
  static constexpr base::quantity::ProductIndex kProduct{0};

  // A stage that takes its product's passes from `passes`, once `gate`
  // opens. It renders as `rendering` says, moves `clock` on, and behaves as
  // `watch` says. All of them outlive the stage.
  // NOLINTNEXTLINE(readability-function-size): the stage's inputs.
  FakeStage(contract::pass::ProductPasses& passes, Rendering rendering,
            ManualClock& clock, Gate& gate, std::uint32_t devices,
            DeviceWatch& watch)
      : passes_(&passes),
        rendering_(rendering),
        clock_(&clock),
        gate_(&gate),
        devices_(devices),
        watch_(&watch) {}

  std::expected<contract::provenance::StageIdentity, base::core::Error>
  Identity() const override {
    return contract::provenance::StageIdentity{};
  }

  std::expected<std::vector<std::string>, base::core::Error> SyncFrame(
      base::quantity::FrameIndex /*number*/,
      std::optional<base::quantity::TimeCode> /*time_code*/) override {
    synced_.feed = passes_->FeedOf(kProduct);
    synced_.render = std::make_unique<ProductRender>();
    synced_.schedule = &passes_->Rendering(kProduct, synced_.render->partial);
    ++syncs_;
    return std::vector<std::string>{"/Render/product"};
  }

  // Returns the product's view of the frame synced last. The view's file
  // pixel aspect ratio counts the frames synced. So each frame's view is
  // its own.
  std::vector<protocol::ProductView> Views() const override {
    return {{.world_to_camera = {},
             .world_to_ndc = {},
             .file_pixel_aspect_ratio = static_cast<float>(syncs_)}};
  }

  std::expected<std::vector<protocol::DeviceCommit>, base::core::Error>
  CommitFrame() override {
    committed_ = std::move(synced_);
    synced_ = {};
    return std::vector<protocol::DeviceCommit>(devices_,
                                               protocol::DeviceCommit{});
  }

  std::expected<void, base::core::Error> FinishFrame() override {
    if (committed_.feed == nullptr || committed_.render == nullptr ||
        committed_.schedule == nullptr) {
      return std::unexpected(base::core::Error(
          base::core::ErrorCode::kInvalidArgument, "no product"));
    }
    ProductRender& render = *committed_.render;
    contract::product::FrameParameters frame;
    // A window of one image tile, the image of kZone.
    frame.image.window = {.first = {0, 0}, .end = {1, 1}};
    frame.samples_per_pixel = base::quantity::SampleCount(rendering_.samples);
    frame.copies = &render.requests;
    frame.partial_films = committed_.schedule;
    gate_->Wait();
    contract::pass::ImageTileCounter counter(
        base::quantity::SampleCount(rendering_.samples), *committed_.feed);
    auto rendered = RenderOn(counter, frame, render, watch_->fails_after);
    if (!rendered.has_value() && watch_->fails_after.has_value()) {
      // The failed device sits out, and another renders on.
      rendered = RenderOn(counter, frame, render, std::nullopt);
    }
    passes_->Finished(kProduct);
    // The stage is done with the partial films and render buffer from
    // here. The render delegate frees them.
    watch_->finished = true;
    return rendered;
  }

 private:
  // What a device does before its feed makes it wait: `hand_over`. A failure
  // stays, and the device takes nothing more.
  class HandOverIdle final : public contract::pass::FeedIdle {
   public:
    explicit HandOverIdle(
        std::function<std::expected<void, base::core::Error>()> hand_over)
        : hand_over_(std::move(hand_over)) {}

    void BeforeWait() override {
      if (handed_.has_value()) {
        handed_ = hand_over_();
      }
    }

    // The first failure of a hand-over, if any.
    [[nodiscard]] const std::expected<void, base::core::Error>& handed() const {
      return handed_;
    }

   private:
    std::function<std::expected<void, base::core::Error>()> hand_over_;
    std::expected<void, base::core::Error> handed_;
  };

  // Renders the passes of `zone` with `render`, in steps of the passes of
  // Rendering::batch, and tells `counter` each step rendered, as a device
  // does.
  template <typename Render>
  std::expected<void, base::core::Error> RenderZone(
      contract::pass::ImageTileCounter& counter,
      const contract::pass::TakenZone& zone, const Render& render) const {
    for (base::quantity::PassIndex first = zone.passes.first;
         first < zone.passes.end;) {
      const contract::film::PassBatch step{
          .first = first,
          .end = std::min(zone.passes.end,
                          first + base::quantity::PassCount(rendering_.batch)),
      };
      if (auto rendered = render(zone.zone, step); !rendered.has_value()) {
        return rendered;
      }
      counter.Rendered({.zone = zone.zone, .passes = step}, zone.zone.size());
      first = step.end;
    }
    return {};
  }

  // Has a device render the product of `frame` from `counter` into
  // `render`. It fails after `fails_after` steps, if set, once it has told
  // the counter what it lost.
  // NOLINTNEXTLINE(readability-function-size): the device's two callbacks.
  std::expected<void, base::core::Error> RenderOn(
      contract::pass::ImageTileCounter& counter,
      const contract::product::FrameParameters& frame, ProductRender& render,
      std::optional<std::uint32_t> fails_after) {
    contract::film::FilmHandOff hand_off(frame, render.layout,
                                         render.hosts.front());
    std::vector<float> film(kFloats, -1.0F);
    const auto copy = [&film](std::span<float> into) {
      std::ranges::copy(film, into.begin());
      return std::expected<void, base::core::Error>();
    };
    std::uint32_t batches = 0;
    const auto render_step = [&](contract::product::Zone zone,
                                 contract::film::PassBatch batch)
        -> std::expected<void, base::core::Error> {
      if (fails_after.has_value() && batches++ == *fails_after) {
        return std::unexpected(base::core::Error(
            base::core::ErrorCode::kUnavailable, "the GPU fell off"));
      }
      for (base::quantity::PassIndex pass = batch.first; pass < batch.end;
           ++pass) {
        // Each pass adds one sample to the mean of those before it.
        const contract::film::PassCounts counts{
            .before = base::quantity::SamplesIn(hand_off.held().In(zone) +
                                                (pass - batch.first)),
            .batch = base::quantity::SampleCount(1),
        };
        for (std::size_t value = 0; value < kMeans; ++value) {
          float& mean = film.at(kPixels + value);
          mean = contract::film::UpdateMean(mean, SampleOf(pass.Value(), value),
                                            counts);
        }
      }
      const std::uint32_t passes = batch.size().Value();
      std::ranges::fill(
          std::span(film).first(kPixels),
          static_cast<float>(hand_off.held().In(zone).Value() + passes));
      clock_->Advance(rendering_.pass_time * passes);
      watch_->rendered += passes;
      hand_off.Add(contract::film::ZonePasses(zone, batch.size()));
      hand_off.Schedule();
      std::expected<void, base::core::Error> handed;
      if (hand_off.IsAsked()) {
        handed = hand_off.Answer(copy);
      }
      if (watch_->waits_for_films) {
        AwaitSent(render.partial);
      }
      return handed;
    };
    HandOverIdle idle([&]() -> std::expected<void, base::core::Error> {
      if (!watch_->hands_over_waiting) {
        return {};
      }
      if (++watch_->waits == watch_->held_wait &&
          watch_->hand_over != nullptr) {
        watch_->hand_over->Wait();
      }
      return hand_off.BeforeWait(copy);
    });
    std::expected<void, base::core::Error> rendered;
    while (rendered.has_value()) {
      const contract::pass::TakenZone zone = counter.TakeZone(kZone, {}, idle);
      if (!idle.handed().has_value()) {
        hand_off.Taking(
            contract::film::ZonePasses(zone.zone, zone.passes.size()));
        rendered = idle.handed();
      } else if (zone.IsEmpty()) {
        break;
      } else {
        hand_off.Taking(
            contract::film::ZonePasses(zone.zone, zone.passes.size()));
        rendered = RenderZone(counter, zone, render_step);
      }
    }
    if (rendered.has_value()) {
      rendered = hand_off.AtTheEnd(copy);
    }
    if (!rendered.has_value()) {
      counter.Lose(hand_off.Lost());
    }
    return rendered;
  }

  // Waits for the render node to send what the device handed over, if
  // anything, as a device slower than the network does. So the passes of
  // each partial film are those handed over when it was due.
  static void AwaitSent(const contract::pass::PartialFilms& partial) {
    const auto start = std::chrono::steady_clock::now();
    while (partial.HandedOver() > base::quantity::ImageTilePassTotal() &&
           std::chrono::steady_clock::now() - start < kPatience) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  contract::pass::ProductPasses* passes_;
  Rendering rendering_;
  ManualClock* clock_;
  Gate* gate_;
  std::uint32_t devices_;
  DeviceWatch* watch_;
  // The frames synced so far.
  std::uint32_t syncs_ = 0;
  // A frame's product: its feed, what it renders into, and its partial
  // films' schedule. Each is null before the frame's sync.
  struct Frame {
    contract::pass::PassFeed* UMBRA_NULLABLE feed = nullptr;
    std::unique_ptr<ProductRender> render;
    contract::product::FilmSchedule* UMBRA_NULLABLE schedule = nullptr;
  };
  // The frame synced last and not yet committed, and the frame committed
  // last.
  Frame synced_;
  Frame committed_;
};

// Holds the render node's writes on a held connection. Once the test arms
// the hold, the next write waits until the test releases it. The write
// waits whatever happens to the connection meanwhile, as a send stalled in
// the kernel does.
class WriteHold {
 public:
  // Holds the render node's next write.
  void Arm() UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    state_ = State::kArmed;
  }

  // Waits up to `timeout` for a write to be held, and says whether one
  // is.
  bool IsHeldWithin(std::chrono::milliseconds timeout) UMBRA_EXCLUDES(mutex_) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const std::scoped_lock lock(mutex_);
    while (state_ != State::kHolding &&
           std::chrono::steady_clock::now() < deadline) {
      changed_.wait_until(mutex_, deadline);
    }
    return state_ == State::kHolding;
  }

  // Releases the write held, and every later write.
  void Release() UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      state_ = State::kReleased;
    }
    changed_.notify_all();
  }

  // Each write calls it. It waits while its write is the one held.
  void Pass() UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    if (state_ != State::kArmed) {
      return;
    }
    state_ = State::kHolding;
    changed_.notify_all();
    while (state_ != State::kReleased) {
      changed_.wait(mutex_);
    }
  }

 private:
  // Where the hold is. Writes go until the hold is armed. The next write
  // is then held. All writes go once the hold is released.
  enum class State : std::uint8_t { kIdle, kArmed, kHolding, kReleased };

  // Guards state_.
  std::mutex mutex_;
  // Signalled as state_ changes.
  std::condition_variable_any changed_;
  State state_ UMBRA_GUARDED_BY(mutex_) = State::kIdle;
};

// Whether more bytes may come through a held pipe.
enum class PipeEnd : std::uint8_t { kOpen, kClosed };

// The bytes that one end of a held connection has written, for the other
// end.
struct HeldPipe {
  // Guards bytes and end, which both ends of the connection touch.
  std::mutex mutex;
  // The bytes written and not yet read.
  std::vector<std::byte> bytes UMBRA_GUARDED_BY(mutex);
  // Whether either end has closed the pipe.
  PipeEnd end UMBRA_GUARDED_BY(mutex) = PipeEnd::kOpen;
};

// One end of a connection in memory, like transport::MakeConnectionPair's.
// A WriteHold, if any, may hold its writes.
class HeldConnection final : public transport::Connection {
 public:
  // The end that writes to `outgoing` and reads from `incoming`. `hold`,
  // if any, holds its writes, and outlives the connection.
  HeldConnection(std::shared_ptr<HeldPipe> outgoing,
                 std::shared_ptr<HeldPipe> incoming,
                 WriteHold* UMBRA_NULLABLE hold)
      : outgoing_(std::move(outgoing)),
        incoming_(std::move(incoming)),
        hold_(hold) {}
  HeldConnection(const HeldConnection&) = delete;
  HeldConnection& operator=(const HeldConnection&) = delete;
  HeldConnection(HeldConnection&&) = delete;
  HeldConnection& operator=(HeldConnection&&) = delete;
  ~HeldConnection() override { HeldConnection::Shut(); }

 private:
  std::expected<std::size_t, base::core::Error> WriteSome(
      std::span<const std::byte> bytes, Flush /*flush*/) override {
    if (hold_ != nullptr) {
      hold_->Pass();
    }
    const std::scoped_lock lock(outgoing_->mutex);
    if (outgoing_->end == PipeEnd::kClosed) {
      return std::unexpected(base::core::Error(
          base::core::ErrorCode::kUnavailable, "the connection closed"));
    }
    outgoing_->bytes.insert(outgoing_->bytes.end(), bytes.begin(), bytes.end());
    return bytes.size();
  }

  std::expected<Chunk, base::core::Error> ReadSome(
      std::span<std::byte> into, std::chrono::nanoseconds /*wait*/) override {
    const std::scoped_lock lock(incoming_->mutex);
    if (incoming_->bytes.empty()) {
      return Chunk{.stream = incoming_->end == PipeEnd::kClosed
                                 ? Stream::kEnded
                                 : Stream::kQuiet,
                   .bytes = base::quantity::Bytes(0)};
    }
    const std::size_t count = std::min(incoming_->bytes.size(), into.size());
    std::ranges::copy(std::span(incoming_->bytes).first(count), into.begin());
    incoming_->bytes.erase(
        incoming_->bytes.begin(),
        incoming_->bytes.begin() + static_cast<std::ptrdiff_t>(count));
    return Chunk{.stream = Stream::kBytes,
                 .bytes = base::quantity::Bytes(count)};
  }

  void Shut() override {
    {
      const std::scoped_lock lock(outgoing_->mutex);
      outgoing_->end = PipeEnd::kClosed;
    }
    const std::scoped_lock lock(incoming_->mutex);
    incoming_->end = PipeEnd::kClosed;
    incoming_->bytes.clear();
  }

  // The pipe to the peer, and the pipe from it, both shared with the
  // peer.
  std::shared_ptr<HeldPipe> outgoing_;
  std::shared_ptr<HeldPipe> incoming_;
  // What holds the writes; null for none.
  WriteHold* UMBRA_NULLABLE hold_;
};

// Returns a connection in memory whose render node's writes `hold` may
// hold.
transport::ConnectionPair HeldConnectionPair(WriteHold& hold) {
  auto up = std::make_shared<HeldPipe>();
  auto down = std::make_shared<HeldPipe>();
  return {
      .render_node = std::make_unique<HeldConnection>(up, down, &hold),
      .coordinator_node = std::make_unique<HeldConnection>(down, up, nullptr),
  };
}

// A partial film as the coordinator node receives it: the passes that its
// means average, [first, end), and the means. The passes of the image tile come
// in order, so a film's first pass is the one after those received before it.
struct Film {
  std::uint32_t first = 0;
  std::uint32_t end = 0;
  std::vector<float> means;
};

// A message that the coordinator node received: its kind, and a copy of its
// payload. The kind is kNone when no message came.
struct Message {
  MessageKind kind = MessageKind::kNone;
  std::vector<std::byte> payload;
};

// The coordinator node that the test plays, and the render node that serves
// it. The render node has `devices` devices and runs on its own thread.
// Its stage renders as `rendering` says. Every zone has T =
// `film_interval`, unless the test says otherwise. The two talk over
// `pair`, in memory.
class RenderNodeRun {
 public:
  RenderNodeRun(
      std::uint32_t devices, Rendering rendering,
      std::chrono::milliseconds film_interval, bool gated = false,
      std::uint32_t frames = 1,
      transport::ConnectionPair pair = transport::MakeConnectionPair())
      : gate_(!gated), film_interval_(film_interval), frames_(frames) {
    coordinator_node_ = std::move(pair.coordinator_node);
    link_.render_node = base::identity::RenderNodeId{1};
    link_.host = base::identity::HostName("render-01");
    link_.control = std::move(pair.render_node);
    RenderNode node{.devices = {}};
    for (std::uint32_t index = 0; index < devices; ++index) {
      node.devices.push_back(
          {.name = contract::metric::DeviceName(
               base::identity::NumaNode{static_cast<std::int32_t>(index)}),
           .kind = contract::metric::DeviceKind::kCpu,
           .memory_bytes = base::quantity::Bytes()});
    }
    thread_ = std::jthread([this, node = std::move(node), rendering, devices] {
      end_ = ServeRun(
          link_, node,
          [this, rendering, devices](const protocol::RunMessage& /*run*/,
                                     contract::pass::ProductPasses& passes)
              -> std::expected<std::unique_ptr<NodeStage>, base::core::Error> {
            return std::make_unique<FakeStage>(passes, rendering, clock_, gate_,
                                               devices, watch_);
          },
          clock_.AsClock(), {}, clock_.AsClock());
    });
  }

  // Ends the run at once when the test did not. The render node sees its
  // coordinator node lost, and the gate lets its device through.
  ~RenderNodeRun() {
    coordinator_node_->Close();
    gate_.Open();
  }

  RenderNodeRun(const RenderNodeRun&) = delete;
  RenderNodeRun& operator=(const RenderNodeRun&) = delete;
  RenderNodeRun(RenderNodeRun&&) = delete;
  RenderNodeRun& operator=(RenderNodeRun&&) = delete;

  // Announces frame `frame`, with one product.
  void Announce(std::uint32_t frame) {
    ASSERT_TRUE(protocol::Send(*coordinator_node_,
                               protocol::FrameAnnouncement{
                                   .frame = base::quantity::FrameIndex(frame),
                                   .time_code = std::nullopt,
                                   .products = {"/Render/product"},
                               })
                    .has_value());
  }

  // Sends the run, accepts the render node, and announces frame 0 with one
  // product. Then waits for the frame's commit.
  void Start() {
    ASSERT_TRUE(
        protocol::Send(
            *coordinator_node_,
            protocol::RunMessage{
                .scene = "/scene.usda",
                .settings = "/Render/final",
                .time_codes =
                    std::vector<std::optional<base::quantity::TimeCode>>(
                        frames_, std::nullopt),
                .current_frame = base::quantity::FrameIndex(0),
            })
            .has_value());
    ASSERT_EQ(Next(kPatience).kind, MessageKind::kReady);
    ASSERT_TRUE(
        coordinator_node_->Send(MessageKind::kAccepted, {}).has_value());
    ASSERT_TRUE(protocol::Send(
                    *coordinator_node_,
                    protocol::FrameAnnouncement{
                        .frame = base::quantity::FrameIndex(0),
                        .time_code = std::nullopt,
                        .products = {"/Render/product"},
                        .next = frames_ > 1 ? std::optional(
                                                  base::quantity::FrameIndex(1))
                                            : std::nullopt,
                    })
                    .has_value());
    ASSERT_EQ(Next(kPatience).kind, MessageKind::kCommitted);
  }

  // Returns the next message within `timeout`, of kind kNone when none
  // comes.
  Message Next(std::chrono::milliseconds timeout) {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < timeout) {
      const auto received =
          coordinator_node_->Receive(std::chrono::milliseconds(20));
      if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
        return {};
      }
      if (received->status == ReceiveStatus::kMessage) {
        return {
            .kind = received->kind,
            .payload = {received->payload.begin(), received->payload.end()},
        };
      }
    }
    return {};
  }

  // Hands passes [first, end) of the product frame to the render node. The
  // zone has T = `film_interval`, or the run's T by default.
  void Hand(std::uint32_t first, std::uint32_t end,
            std::optional<std::chrono::milliseconds> film_interval = {}) {
    ASSERT_TRUE(protocol::Send(
                    *coordinator_node_,
                    protocol::HandedZone{
                        .product = ProductFrameOf(0, 0),
                        .zone = kZone,
                        .passes = BatchOf(first, end),
                        .film_interval = film_interval.value_or(film_interval_),
                    })
                    .has_value());
    handed_ = std::max(handed_, end);
  }

  // Receives the partial films until they hold `passes` passes. Counts the
  // zone requests that come meanwhile.
  std::vector<Film> FilmsOf(std::uint64_t passes) {
    std::vector<Film> films;
    std::uint64_t received = 0;
    std::optional<Film> arriving;
    while (received < passes) {
      if (returned_.has_value() && folded_ >= returned_->first) {
        Hand(returned_->first, returned_->second);
        returned_.reset();
      }
      const Message message = Next(kPatience);
      if (message.kind == MessageKind::kZoneRequest) {
        ++requests_;
      } else if (message.kind == MessageKind::kHeartbeat) {
        // A run whose passes take longer than a heartbeat's interval beats.
      } else if (message.kind == MessageKind::kFilmReady) {
        // Grants every partial film at once, as a coordinator node does when
        // partial films cost it nothing.
        const auto ready = protocol::ReadFilmReady(message.payload);
        EXPECT_TRUE(ready.has_value());
        EXPECT_TRUE(
            protocol::Send(*coordinator_node_,
                           protocol::FilmGrant{.product = ready->product})
                .has_value());
      } else if (message.kind == MessageKind::kPassesLost) {
        // Hands the lost passes out again, as a coordinator node does, once
        // the films of the passes before them have come. They are the last
        // ones handed out.
        const auto lost = protocol::ReadPassesLost(message.payload);
        EXPECT_TRUE(lost.has_value());
        if (lost.has_value()) {
          EXPECT_EQ(lost->passes,
                    contract::film::ZonePasses(kZone, lost->passes.In(kZone)));
          returned_ =
              std::pair(handed_ - lost->passes.In(kZone).Value(), handed_);
          lost_.push_back(*lost);
        }
      } else if (message.kind == MessageKind::kFilmHeader) {
        auto head = protocol::ReadFilmHead(message.payload);
        EXPECT_TRUE(head.has_value());
        EXPECT_EQ(head->floats.Value(), kFloats);
        EXPECT_EQ(head->passes,
                  contract::film::ZonePasses(kZone, head->passes.In(kZone)));
        arriving = Film{.first = folded_,
                        .end = folded_ + head->passes.In(kZone).Value(),
                        .means = {}};
      } else if (message.kind == MessageKind::kFilmChunk) {
        const auto chunk = protocol::ReadFilmChunk(message.payload);
        EXPECT_TRUE(chunk.has_value() && arriving.has_value());
        const std::size_t at = arriving->means.size();
        arriving->means.resize(at + (chunk->bytes.size() / sizeof(float)));
        std::ranges::copy(chunk->bytes,
                          std::as_writable_bytes(std::span(arriving->means))
                              .subspan(at * sizeof(float))
                              .begin());
        if (arriving->means.size() == kFloats) {
          received += arriving->end - arriving->first;
          folded_ = arriving->end;
          films.push_back(*std::move(arriving));
          arriving.reset();
        }
      } else {
        ADD_FAILURE() << "no film, or a "
                      << transport::MessageKindName(message.kind);
        return films;
      }
    }
    return films;
  }

  // Ends the run as a coordinator node does. It reads the render node's figures
  // of its last frame, and closes the connection. Returns how the render
  // node saw the run end.
  RunEnd End() {
    EXPECT_TRUE(coordinator_node_->Send(MessageKind::kEnd, {}).has_value());
    for (Message message = Next(kPatience); message.kind != MessageKind::kNone;
         message = Next(kPatience)) {
      if (message.kind == MessageKind::kFigures) {
        break;
      }
    }
    coordinator_node_->Close();
    thread_.join();
    return end_;
  }

  // Closes the coordinator node's end of the connection, as a coordinator node
  // does once a render node has left.
  void Close() { coordinator_node_->Close(); }

  // Asks the render node to leave the run (kStop).
  void Stop() {
    EXPECT_TRUE(coordinator_node_->Send(MessageKind::kStop, {}).has_value());
  }

  // Waits for the render node's run to end by itself, and returns how it
  // ended.
  RunEnd Ended() {
    thread_.join();
    return end_;
  }

  // Waits until the stage's device has rendered `passes` passes.
  void AwaitRendered(std::uint32_t passes) {
    const auto start = std::chrono::steady_clock::now();
    while (watch_.rendered < passes &&
           std::chrono::steady_clock::now() - start < kPatience) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_GE(watch_.rendered, passes);
  }

  // Waits until the render node has received every message sent to it so
  // far. The render node acts on each message on the thread that receives,
  // before it receives the next. So by then it has acted on all messages
  // but the last.
  void AwaitReceived() {
    const network::transport::MessageCount sent =
        coordinator_node_->figures().sent_messages;
    const auto start = std::chrono::steady_clock::now();
    while (link_.control->figures().received_messages < sent &&
           std::chrono::steady_clock::now() - start < kPatience) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_GE(link_.control->figures().received_messages, sent);
  }

  // Waits until the stage's device has been about to hand its film over
  // before a wait, `waits` times.
  void AwaitWaits(std::uint32_t waits) {
    const auto start = std::chrono::steady_clock::now();
    while (watch_.waits < waits &&
           std::chrono::steady_clock::now() - start < kPatience) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_GE(watch_.waits, waits);
  }

  // Returns the next message of `kind` within `timeout`, of kind kNone
  // when none comes. TakenZone requests and heartbeats meanwhile are skipped.
  Message NextOf(MessageKind kind, std::chrono::milliseconds timeout) {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < timeout) {
      Message message = Next(timeout);
      if (message.kind == kind || message.kind == MessageKind::kNone) {
        return message;
      }
      if (message.kind != MessageKind::kZoneRequest &&
          message.kind != MessageKind::kHeartbeat) {
        ADD_FAILURE() << "a " << transport::MessageKindName(message.kind);
        return {};
      }
    }
    return {};
  }

  // Grants the partial film of the product frame, and receives it whole.
  // Returns its passes.
  base::quantity::PassCount GrantAndReceive() {
    EXPECT_TRUE(
        protocol::Send(*coordinator_node_,
                       protocol::FilmGrant{.product = ProductFrameOf(0, 0)})
            .has_value());
    const Message head = NextOf(MessageKind::kFilmHeader, kPatience);
    auto read = protocol::ReadFilmHead(head.payload);
    if (!read.has_value()) {
      ADD_FAILURE() << "no film";
      return {};
    }
    std::size_t floats = 0;
    while (floats < kFloats) {
      const Message chunk = NextOf(MessageKind::kFilmChunk, kPatience);
      const auto bytes = protocol::ReadFilmChunk(chunk.payload);
      if (!bytes.has_value()) {
        ADD_FAILURE() << "no chunk";
        return {};
      }
      floats += bytes->bytes.size() / sizeof(float);
    }
    return read->passes.In(kZone);
  }

  // What the stage's device does and counts.
  [[nodiscard]] DeviceWatch& watch() { return watch_; }

  // The coordinator node's end of the connection.
  [[nodiscard]] transport::Connection* coordinator_node() {
    return coordinator_node_.get();
  }

  // The clock that the render node and its stage read.
  [[nodiscard]] ManualClock& clock() { return clock_; }

  // Whether the render node closes the connection within kPatience,
  // whatever it sends meanwhile.
  bool AwaitClosed() {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < kPatience) {
      const auto received =
          coordinator_node_->Receive(std::chrono::milliseconds(20));
      if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
        return true;
      }
    }
    return false;
  }

  // The zone requests that FilmsOf received.
  [[nodiscard]] std::uint32_t requests() const { return requests_; }
  // The losses that FilmsOf received, in order.
  [[nodiscard]] const std::vector<protocol::PassesLost>& lost() const {
    return lost_;
  }
  // What the stage's device waits on.
  [[nodiscard]] Gate& gate() { return gate_; }

 private:
  ManualClock clock_;
  Gate gate_;
  DeviceWatch watch_;
  std::chrono::milliseconds film_interval_;
  std::uint32_t frames_;
  std::unique_ptr<transport::Connection> coordinator_node_;
  transport::Link link_;
  RunEnd end_ = RunEnd::kCoordinatorNodeLost;
  std::uint32_t requests_ = 0;
  std::vector<protocol::PassesLost> lost_;
  // The end of the passes handed out, the passes of the films received, and
  // the lost passes to hand out again once those before them are received.
  std::uint32_t handed_ = 0;
  std::uint32_t folded_ = 0;
  std::optional<std::pair<std::uint32_t, std::uint32_t>> returned_;
  // The render node's thread. It is last, so it stops before what it
  // uses.
  std::jthread thread_;
};

// The passes of a film, [first, end).
using FilmPasses = std::pair<std::uint32_t, std::uint32_t>;

// Returns the passes of `films`, in their order.
std::vector<FilmPasses> PassesOf(const std::vector<Film>& films) {
  std::vector<FilmPasses> passes;
  for (const Film& film : films) {
    passes.emplace_back(film.first, film.end);
  }
  return passes;
}

// Expects each of `films` to hold the mean of SampleOf over exactly its
// passes. Each pixel's count must equal the number of those passes. So
// each film holds whole passes, and each pass is in one film.
void ExpectMeansOfTheirPasses(const std::vector<Film>& films) {
  for (const Film& film : films) {
    for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
      EXPECT_EQ(film.means.at(pixel),
                static_cast<float>(film.end - film.first));
    }
    for (std::size_t value = 0; value < kMeans; ++value) {
      double sum = 0.0;
      for (std::uint32_t pass = film.first; pass < film.end; ++pass) {
        sum += static_cast<double>(SampleOf(pass, value));
      }
      EXPECT_NEAR(film.means.at(kPixels + value),
                  sum / static_cast<double>(film.end - film.first), 1e-4);
    }
  }
}

// A render node asks for passes while it holds fewer than its devices,
// with one request outstanding. The render node has 2 devices. The
// requests go this way:
//
// 1. The render node asks once its frame is committed. It waits for that
//    request's zone before it asks again.
// 2. A zone of 1 pass leaves it below its 2 devices, so it asks again.
// 3. A zone of 2 more passes leaves it at 3, so it does not ask.
// 4. Once the device takes passes, the passes at hand fall below 2. The
//    render node asks again, once, since nothing answers.
TEST(RenderNodeTest, AsksBelowItsDevicesWithOneRequestOutstanding) {
  RenderNodeRun run(2, {.samples = 4, .batch = 1, .pass_time = {}},
                    std::chrono::milliseconds(1000), /*gated=*/true);
  run.Start();

  EXPECT_EQ(run.Next(kPatience).kind, MessageKind::kZoneRequest);
  EXPECT_EQ(run.Next(kQuiet).kind, MessageKind::kNone);
  run.Hand(0, 1);
  EXPECT_EQ(run.Next(kPatience).kind, MessageKind::kZoneRequest);
  run.Hand(1, 3);
  EXPECT_EQ(run.Next(kQuiet).kind, MessageKind::kNone);

  // The product has 3 passes for this render node. An empty zone ends
  // its feed once they are taken.
  run.Hand(0, 0);
  run.gate().Open();
  const std::vector<Film> films = run.FilmsOf(3);

  EXPECT_EQ(run.requests(), 1U);
  ExpectMeansOfTheirPasses(films);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// A render node sends a partial film of whole passes every T. A pass takes
// 0.4 s, and T = 1 s. The device that finishes a pass at or after T hands
// its film over at once. So each partial film holds the 3 passes rendered
// since the last. The last pass goes alone, at once, without waiting for
// T. It is the product frame's last partial film.
TEST(RenderNodeTest, SendsAFilmOfWholePassesEveryT) {
  RenderNodeRun run(
      1,
      {.samples = 10, .batch = 1, .pass_time = std::chrono::milliseconds(400)},
      std::chrono::milliseconds(1000));
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kZoneRequest);
  run.Hand(0, 10);
  run.Hand(0, 0);

  const std::vector<Film> films = run.FilmsOf(10);

  EXPECT_EQ(PassesOf(films),
            (std::vector<FilmPasses>{{0, 3}, {3, 6}, {6, 9}, {9, 10}}));
  ExpectMeansOfTheirPasses(films);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// A render node sends a partial film per pass when a pass takes longer
// than T. A pass takes 2.5 s, and T = 1 s. Each pass finishes after T, so
// each goes in a partial film of its own.
TEST(RenderNodeTest, SendsAFilmPerPassWhenAPassTakesLongerThanT) {
  RenderNodeRun run(
      1,
      {.samples = 3, .batch = 1, .pass_time = std::chrono::milliseconds(2500)},
      std::chrono::milliseconds(1000));
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kZoneRequest);
  run.Hand(0, 3);
  run.Hand(0, 0);

  const std::vector<Film> films = run.FilmsOf(3);

  EXPECT_EQ(PassesOf(films), (std::vector<FilmPasses>{{0, 1}, {1, 2}, {2, 3}}));
  ExpectMeansOfTheirPasses(films);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// A render node sends its partial films every T of the last zone. A pass
// takes 0.4 s. The coordinator node hands a zone with T = 1 s, then one with
// T = 2 s, before the device starts. So each partial film holds the 5
// passes of 2 s, where T = 1 s would give partial films of 3. The render
// node receives on its own thread. So the device starts only once the
// render node has taken the zone with T = 2 s.
TEST(RenderNodeTest, SendsItsFilmsEveryTOfTheLastZone) {
  RenderNodeRun run(
      1,
      {.samples = 10, .batch = 1, .pass_time = std::chrono::milliseconds(400)},
      std::chrono::milliseconds(1000), /*gated=*/true);
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kZoneRequest);
  run.Hand(0, 4, std::chrono::milliseconds(1000));
  run.Hand(4, 10, std::chrono::milliseconds(2000));
  run.Hand(0, 0, std::chrono::milliseconds(2000));
  run.AwaitReceived();
  run.gate().Open();

  const std::vector<Film> films = run.FilmsOf(10);

  EXPECT_EQ(PassesOf(films), (std::vector<FilmPasses>{{0, 5}, {5, 10}}));
  ExpectMeansOfTheirPasses(films);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// A render node sends the last zone's partial film at once. A batch holds
// 2 passes of 0.2 s, and T = 1 s. No partial film goes before T, and each
// holds whole batches. The 4 passes take 0.8 s. They go at once, in one
// partial film, as the device leaves the product frame.
TEST(RenderNodeTest, SendsTheLastZonesFilmAtOnce) {
  RenderNodeRun run(
      1,
      {.samples = 4, .batch = 2, .pass_time = std::chrono::milliseconds(200)},
      std::chrono::milliseconds(1000));
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kZoneRequest);
  run.Hand(0, 4);
  run.Hand(0, 0);

  const std::vector<Film> films = run.FilmsOf(4);

  EXPECT_EQ(PassesOf(films), (std::vector<FilmPasses>{{0, 4}}));
  ExpectMeansOfTheirPasses(films);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// A device that fails as it renders sends the passes it lost back, and
// the render node renders on. A pass takes 0.4 s, and T = 1 s. The case
// goes this way:
//
// 1. The device takes the image tile with passes 0 to 9. It renders passes 0
//    to 3, and hands its film over after T.
// 2. The device fails on pass 4. It loses passes 4 to 9, and the passes in
//    its film. The render node sends them back (kPassesLost), with the number
//    of them finished.
// 3. The coordinator node hands them out again. Another device renders
//    them.
//
// Every pass reaches one partial film, which holds the mean of exactly its
// passes. The device renders on as its films go, so where T cuts them
// varies from run to run.
TEST(RenderNodeTest, SendsThePassesOfAFailedDeviceBackAndRendersOn) {
  RenderNodeRun run(
      2,
      {.samples = 10, .batch = 1, .pass_time = std::chrono::milliseconds(400)},
      std::chrono::milliseconds(1000));
  run.watch().hands_over_waiting = true;
  run.watch().waits_for_films = false;
  run.watch().fails_after = 4;
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kZoneRequest);
  run.Hand(0, 10);

  const std::vector<Film> films = run.FilmsOf(10);
  run.Hand(0, 0);

  ASSERT_EQ(run.lost().size(), 1U);
  const protocol::PassesLost& lost = run.lost().front();
  EXPECT_EQ(lost.product, ProductFrameOf(0, 0));
  // The lost passes are the last ones, 6 at least: pass 4, which the device
  // failed on, and those after it. The others it finished.
  EXPECT_GE(lost.passes.In(kZone), base::quantity::PassCount(6));
  EXPECT_EQ(lost.finished + base::quantity::ImageTilePassTotal(6),
            contract::film::ImageTilePasses(lost.passes));
  std::uint32_t end = 0;
  for (const Film& film : films) {
    EXPECT_EQ(film.first, end);
    end = film.end;
  }
  EXPECT_EQ(end, 10U);
  ExpectMeansOfTheirPasses(films);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// A render node gives a frame up once the next frame is announced. Here
// the frame has no pass left for the render node, and its request goes
// unanswered. The coordinator node moves on to frame 1 without it. The case
// goes this way:
//
// 1. The device waits for passes of frame 0, and leaves frame 0.
// 2. The render node sends the figures of frame 0.
// 3. The render node commits frame 1, with the product's view of frame 1.
//    That view was synced while frame 0 rendered.
TEST(RenderNodeTest, GivesAFrameUpOnceTheNextIsAnnounced) {
  RenderNodeRun run(1, {.samples = 4, .batch = 1, .pass_time = {}},
                    std::chrono::milliseconds(1000), /*gated=*/false,
                    /*frames=*/2);
  run.Start();
  EXPECT_EQ(run.Next(kPatience).kind, MessageKind::kZoneRequest);

  run.Announce(1);

  // The figures of the frame that the render node gives up go first.
  Message committed = run.Next(kPatience);
  bool figures = false;
  while (committed.kind == MessageKind::kHeartbeat ||
         committed.kind == MessageKind::kFigures) {
    figures = figures || committed.kind == MessageKind::kFigures;
    committed = run.Next(kPatience);
  }
  EXPECT_TRUE(figures);
  ASSERT_EQ(committed.kind, MessageKind::kCommitted);
  const auto read = protocol::ReadCommitted(committed.payload);
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(read->frame.Value(), 1U);
  ASSERT_EQ(read->views.size(), 1U);
  EXPECT_EQ(read->views.front().file_pixel_aspect_ratio, 2.0F);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// Returns a copy of the first message that `connection` receives within
// kPatience.
Message FirstOf(transport::Connection& connection) {
  const auto start = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - start < kPatience) {
    const auto received = connection.Receive(std::chrono::milliseconds(20));
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      return {};
    }
    if (received->status == ReceiveStatus::kMessage) {
      return {
          .kind = received->kind,
          .payload = {received->payload.begin(), received->payload.end()},
      };
    }
  }
  return {};
}

// Returns the first message that `connection` receives within kPatience and
// that is no heartbeat, as FirstOf does.
Message FirstButHeartbeatsOf(transport::Connection& connection) {
  const auto start = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - start < kPatience) {
    Message message = FirstOf(connection);
    if (message.kind != MessageKind::kHeartbeat) {
      return message;
    }
  }
  return {};
}

// Waits until the render node of `link` has received every message that
// `coordinator_node` has sent.
void AwaitReceived(const transport::Link& link,
                   const transport::Connection& coordinator_node) {
  const auto start = std::chrono::steady_clock::now();
  while (link.control->figures().received_messages <
             coordinator_node.figures().sent_messages &&
         std::chrono::steady_clock::now() - start < kPatience) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_GE(link.control->figures().received_messages,
            coordinator_node.figures().sent_messages);
}

// A render node that serves a run on `link`, on its own thread. `open`
// opens its stage. The render node leaves once `leave` is requested, and judges
// the coordinator node's silence by `silence`. End joins the thread and returns
// how the run ended.
class OpenedBy {
 public:
  OpenedBy(transport::Link& link, StageOpener open, std::stop_token leave = {},
           protocol::Clock silence = protocol::SteadyClock(),
           protocol::NodeOrigin origin = protocol::NodeOrigin::kJoined)
      : thread_([this, &link, open = std::move(open), leave = std::move(leave),
                 silence = std::move(silence), origin] {
          end_ =
              ServeRun(link,
                       {.devices = {{.name = "cpu0",
                                     .kind = contract::metric::DeviceKind::kCpu,
                                     .memory_bytes = base::quantity::Bytes()}},
                        .origin = origin},
                       open, protocol::SteadyClock(), leave, silence);
        }) {}

  // Waits for the run to end, and returns how it ended.
  RunEnd End() {
    thread_.join();
    return end_;
  }

 private:
  RunEnd end_ = RunEnd::kCoordinatorNodeLost;
  std::thread thread_;
};

// Returns a run of one frame of /scene.usda, at the default time.
protocol::RunMessage OneFrameRun() {
  return {
      .scene = "/scene.usda",
      .settings = "/Render/final",
      .time_codes = {std::nullopt},
      .current_frame = base::quantity::FrameIndex(0),
  };
}

// A stage of `identity` that opens and renders nothing. Each frame finishes as
// `finished` says.
class IdentifiedStage final : public NodeStage {
 public:
  explicit IdentifiedStage(contract::provenance::StageIdentity identity,
                           std::expected<void, base::core::Error> finished = {})
      : identity_(std::move(identity)), finished_(std::move(finished)) {}

  std::expected<contract::provenance::StageIdentity, base::core::Error>
  Identity() const override {
    return identity_;
  }
  std::expected<std::vector<std::string>, base::core::Error> SyncFrame(
      base::quantity::FrameIndex /*number*/,
      std::optional<base::quantity::TimeCode> /*time_code*/) override {
    return std::vector<std::string>{};
  }
  std::expected<std::vector<protocol::DeviceCommit>, base::core::Error>
  CommitFrame() override {
    return std::vector<protocol::DeviceCommit>{};
  }
  std::expected<void, base::core::Error> FinishFrame() override {
    return finished_;
  }

 private:
  contract::provenance::StageIdentity identity_;
  std::expected<void, base::core::Error> finished_;
};

// A render node joins with the stage identity of the stage it opened. The
// stage has one layer and an OpenColorIO config. The join carries that
// identity. The coordinator node then refuses the render node, and its run
// ends as refused.
TEST(RenderNodeTest, JoinsWithTheIdentityOfTheStageItOpened) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Link link{
      .render_node = base::identity::RenderNodeId{2},
      .peer = {},
      .host = base::identity::HostName("render-02"),
      .control = std::move(pair.render_node),
  };
  const contract::provenance::StageIdentity identity{
      .layers = {{.identifier = "/scene.usda", .sha1 = "aaaa"}},
      .color_config = {.source = "ocio://cg-config-latest", .sha1 = "bbbb"},
  };
  OpenedBy node(
      link,
      [&identity](const protocol::RunMessage&, contract::pass::ProductPasses&)
          -> std::expected<std::unique_ptr<NodeStage>, base::core::Error> {
        return std::make_unique<IdentifiedStage>(identity);
      });
  ASSERT_TRUE(
      protocol::Send(*pair.coordinator_node, OneFrameRun()).has_value());

  const Message join = FirstOf(*pair.coordinator_node);
  ASSERT_EQ(join.kind, MessageKind::kReady);
  const auto read = protocol::ReadReady(join.payload);
  ASSERT_TRUE(read.has_value()) << read.error().message();
  EXPECT_EQ(read->identity, identity);

  ASSERT_TRUE(protocol::Send(*pair.coordinator_node,
                             protocol::Refusal{.reason = "another $OCIO"})
                  .has_value());
  EXPECT_EQ(node.End(), RunEnd::kRefused);
}

// A render node says in its join how it came to the run. The render node that
// the coordinator node's command started joins as forked, and one that
// joined from the cluster as joined.
TEST(RenderNodeTest, JoinsSayingHowItCameToTheRun) {
  for (const protocol::NodeOrigin origin :
       {protocol::NodeOrigin::kJoined, protocol::NodeOrigin::kForked}) {
    transport::ConnectionPair pair = transport::MakeConnectionPair();
    transport::Link link{
        .render_node = base::identity::RenderNodeId{2},
        .peer = {},
        .host = base::identity::HostName("render-02"),
        .control = std::move(pair.render_node),
    };
    OpenedBy node(
        link,
        [](const protocol::RunMessage&, contract::pass::ProductPasses&)
            -> std::expected<std::unique_ptr<NodeStage>, base::core::Error> {
          return std::make_unique<IdentifiedStage>(
              contract::provenance::StageIdentity{});
        },
        {}, protocol::SteadyClock(), origin);
    ASSERT_TRUE(
        protocol::Send(*pair.coordinator_node, OneFrameRun()).has_value());

    const Message join = FirstOf(*pair.coordinator_node);
    ASSERT_EQ(join.kind, MessageKind::kReady);
    const auto read = protocol::ReadReady(join.payload);
    ASSERT_TRUE(read.has_value()) << read.error().message();
    EXPECT_EQ(read->origin, origin);

    ASSERT_TRUE(protocol::Send(*pair.coordinator_node,
                               protocol::Refusal{.reason = "a test"})
                    .has_value());
    EXPECT_EQ(node.End(), RunEnd::kRefused);
  }
}

// A run may end before it needs a render node: every frame may be far enough
// already. The coordinator node then sends kEnd, to a render node that it has
// sent no run yet, or to one that waits to be accepted. Neither has lost it.
TEST(RenderNodeTest, ARunThatEndsBeforeTheRenderNodeJoinsHasEnded) {
  for (const bool run_sent : {false, true}) {
    SCOPED_TRACE(run_sent);
    transport::ConnectionPair pair = transport::MakeConnectionPair();
    transport::Link link{
        .render_node = base::identity::RenderNodeId{2},
        .peer = {},
        .host = base::identity::HostName("render-02"),
        .control = std::move(pair.render_node),
    };
    OpenedBy node(
        link,
        [](const protocol::RunMessage&, contract::pass::ProductPasses&)
            -> std::expected<std::unique_ptr<NodeStage>, base::core::Error> {
          return std::make_unique<IdentifiedStage>(
              contract::provenance::StageIdentity{});
        });
    if (run_sent) {
      ASSERT_TRUE(
          protocol::Send(*pair.coordinator_node, OneFrameRun()).has_value());
    }
    ASSERT_TRUE(pair.coordinator_node->Send(MessageKind::kEnd, {}).has_value());
    EXPECT_EQ(node.End(), RunEnd::kRunEnded);
  }
}

// A render node that cannot open the stage leaves and says why. The
// stage's file does not exist. The leave is for a problem, and names the scene
// and the error. The run fails.
TEST(RenderNodeTest, LeavesSayingWhyWhenItCannotOpenTheStage) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Link link{
      .render_node = base::identity::RenderNodeId{2},
      .peer = {},
      .host = base::identity::HostName("render-02"),
      .control = std::move(pair.render_node),
  };
  OpenedBy node(
      link,
      [](const protocol::RunMessage&, contract::pass::ProductPasses&)
          -> std::expected<std::unique_ptr<NodeStage>, base::core::Error> {
        return std::unexpected(base::core::Error(
            base::core::ErrorCode::kNotFound, "no such file"));
      });
  ASSERT_TRUE(
      protocol::Send(*pair.coordinator_node, OneFrameRun()).has_value());

  const Message leave = FirstOf(*pair.coordinator_node);
  ASSERT_EQ(leave.kind, MessageKind::kBye);
  const auto read = protocol::ReadBye(leave.payload);
  ASSERT_TRUE(read.has_value()) << read.error().message();
  EXPECT_EQ(read->cause, protocol::LeaveCause::kProblem);
  EXPECT_EQ(read->reason, "cannot open /scene.usda: no such file");
  // The coordinator node closes the connection of a render node that left.
  pair.coordinator_node->Close();
  EXPECT_EQ(node.End(), RunEnd::kFailed);
}

// Returns the render node's end of `pair`, as render node 2 on render-02.
transport::Link LinkOf(transport::ConnectionPair& pair) {
  return {
      .render_node = base::identity::RenderNodeId{2},
      .peer = {},
      .host = base::identity::HostName("render-02"),
      .control = std::move(pair.render_node),
  };
}

// Opens a stage that renders nothing, at once.
std::expected<std::unique_ptr<NodeStage>, base::core::Error> OpenAtOnce(
    const protocol::RunMessage& /*run*/,
    contract::pass::ProductPasses& /*passes*/) {
  return std::make_unique<IdentifiedStage>(
      contract::provenance::StageIdentity{});
}

// Expects `message` to be the leave of a render node that was asked to stop
// before it took part in a frame. So it holds no figures.
void ExpectLeaveAsAsked(const Message& message) {
  ASSERT_EQ(message.kind, MessageKind::kBye)
      << transport::MessageKindName(message.kind);
  const auto left = protocol::ReadBye(message.payload);
  ASSERT_TRUE(left.has_value()) << left.error().message();
  EXPECT_EQ(left->cause, protocol::LeaveCause::kAsked);
  EXPECT_EQ(left->reason, "it was asked to stop");
  EXPECT_TRUE(left->message.empty());
  EXPECT_FALSE(left->figures.has_value());
}

// A render node opens the stage that the run names, with the run's image tile
// order. The coordinator node read the order from the RenderSettings prim, and
// the render node takes it from the run, not from the stage.
TEST(RenderNodeTest, OpensTheStageOfTheRunWithItsImageTileOrder) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Link link = LinkOf(pair);
  std::promise<protocol::RunMessage> opened;
  OpenedBy node(link, [&opened](const protocol::RunMessage& run,
                                contract::pass::ProductPasses& passes) {
    opened.set_value(run);
    return OpenAtOnce(run, passes);
  });
  protocol::RunMessage run = OneFrameRun();
  run.image_tile_order = contract::product::ImageTileOrder::kSpiral;
  ASSERT_TRUE(protocol::Send(*pair.coordinator_node, run).has_value());

  const protocol::RunMessage seen = opened.get_future().get();
  EXPECT_EQ(seen.scene, "/scene.usda");
  EXPECT_EQ(seen.settings, "/Render/final");
  EXPECT_EQ(seen.image_tile_order, contract::product::ImageTileOrder::kSpiral);
  pair.coordinator_node->Close();
  EXPECT_EQ(node.End(), RunEnd::kCoordinatorNodeLost);
}

// A render node whose devices are of the other kind than the run's leaves
// before it opens the stage. The leave names both kinds, and is for no problem.
// The case is a run on GPUs, and a render node of one CPU device.
TEST(RenderNodeTest, LeavesARunOfTheOtherKindBeforeItOpensTheStage) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Link link = LinkOf(pair);
  std::atomic<bool> opened{false};
  OpenedBy node(link, [&opened](const protocol::RunMessage& run,
                                contract::pass::ProductPasses& passes) {
    opened = true;
    return OpenAtOnce(run, passes);
  });
  protocol::RunMessage run = OneFrameRun();
  run.kind = contract::metric::DeviceKind::kGpu;
  ASSERT_TRUE(protocol::Send(*pair.coordinator_node, run).has_value());

  const Message leave = FirstOf(*pair.coordinator_node);
  ASSERT_EQ(leave.kind, MessageKind::kBye);
  const auto read = protocol::ReadBye(leave.payload);
  ASSERT_TRUE(read.has_value()) << read.error().message();
  EXPECT_EQ(read->cause, protocol::LeaveCause::kOtherKind);
  EXPECT_EQ(read->reason,
            "the run renders on GPU devices, and this render node has CPU "
            "devices");
  pair.coordinator_node->Close();
  EXPECT_EQ(node.End(), RunEnd::kOtherKind);
  EXPECT_FALSE(opened);
}

// A render node asked to stop while it waits for the run leaves, and says that
// it was asked to. The coordinator node has not sent the run yet.
TEST(RenderNodeTest, LeavesWhenAskedToStopBeforeItHasTheRun) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Link link = LinkOf(pair);
  std::stop_source stop;
  OpenedBy node(link, OpenAtOnce, stop.get_token());

  stop.request_stop();

  ExpectLeaveAsAsked(FirstOf(*pair.coordinator_node));
  pair.coordinator_node->Close();
  EXPECT_EQ(node.End(), RunEnd::kLeft);
}

// A render node asked to stop while its stage opens leaves once the stage is
// open. It never says that it is ready.
TEST(RenderNodeTest, LeavesWhenAskedToStopWhileItsStageOpens) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Link link = LinkOf(pair);
  std::stop_source stop;
  OpenedBy node(
      link,
      [&stop](const protocol::RunMessage& run,
              contract::pass::ProductPasses& passes) {
        stop.request_stop();
        return OpenAtOnce(run, passes);
      },
      stop.get_token());
  ASSERT_TRUE(
      protocol::Send(*pair.coordinator_node, OneFrameRun()).has_value());

  ExpectLeaveAsAsked(FirstButHeartbeatsOf(*pair.coordinator_node));
  pair.coordinator_node->Close();
  EXPECT_EQ(node.End(), RunEnd::kLeft);
}

// A render node asked to stop once it is ready leaves without waiting for the
// answer. The coordinator node never accepts it.
TEST(RenderNodeTest, LeavesWhenAskedToStopBeforeItIsAccepted) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Link link = LinkOf(pair);
  std::stop_source stop;
  OpenedBy node(link, OpenAtOnce, stop.get_token());
  ASSERT_TRUE(
      protocol::Send(*pair.coordinator_node, OneFrameRun()).has_value());
  ASSERT_EQ(FirstButHeartbeatsOf(*pair.coordinator_node).kind,
            MessageKind::kReady);

  stop.request_stop();

  ExpectLeaveAsAsked(FirstButHeartbeatsOf(*pair.coordinator_node));
  pair.coordinator_node->Close();
  EXPECT_EQ(node.End(), RunEnd::kLeft);
}

// A render node loses a coordinator node that falls silent before it accepts
// the render node. A silence of exactly kSilence is not too long yet. Past it,
// the render node closes the connection, and its run ends with the coordinator
// node lost.
TEST(RenderNodeTest, LosesACoordinatorNodeSilentBeforeItAccepts) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Link link = LinkOf(pair);
  ManualClock silence;
  OpenedBy node(link, OpenAtOnce, {}, silence.AsClock());
  ASSERT_TRUE(
      protocol::Send(*pair.coordinator_node, OneFrameRun()).has_value());
  ASSERT_EQ(FirstButHeartbeatsOf(*pair.coordinator_node).kind,
            MessageKind::kReady);

  silence.Advance(protocol::kSilence);
  std::this_thread::sleep_for(kQuiet);
  EXPECT_TRUE(
      pair.coordinator_node->Send(MessageKind::kHeartbeat, {}).has_value());
  AwaitReceived(link, *pair.coordinator_node);

  // The silence starts over once the render node has acted on the heartbeat.
  // That comes just after it received it, so the test advances the clock until
  // the render node closes the connection.
  bool closed = false;
  const auto start = std::chrono::steady_clock::now();
  while (!closed && std::chrono::steady_clock::now() - start < kPatience) {
    silence.Advance(protocol::kSilence + std::chrono::milliseconds(1));
    const auto received = pair.coordinator_node->Receive(kQuiet);
    closed =
        !received.has_value() || received->status == ReceiveStatus::kClosed;
  }
  EXPECT_TRUE(closed);
  pair.coordinator_node->Close();
  EXPECT_EQ(node.End(), RunEnd::kCoordinatorNodeLost);
}

// A stage that takes longer than kSilence to open does not make the render node
// lose its coordinator node. The render node reads nothing while the stage
// opens. The heartbeat that came meanwhile is the first thing it reads after,
// and it judges no silence before that. Then it is accepted, and serves the run
// to its end.
TEST(RenderNodeTest, KeepsTheCoordinatorNodeWhileItsStageOpensForLong) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Connection& coordinator_node = *pair.coordinator_node;
  transport::Link link = LinkOf(pair);
  ManualClock silence;
  Gate opening(false);
  Gate beaten(false);
  OpenedBy node(
      link,
      [&](const protocol::RunMessage& run,
          contract::pass::ProductPasses& passes) {
        opening.Open();
        beaten.Wait();
        return OpenAtOnce(run, passes);
      },
      {}, silence.AsClock());
  EXPECT_TRUE(protocol::Send(coordinator_node, OneFrameRun()).has_value());
  opening.Wait();
  silence.Advance(2 * protocol::kSilence);
  EXPECT_TRUE(coordinator_node.Send(MessageKind::kHeartbeat, {}).has_value());
  beaten.Open();

  EXPECT_EQ(FirstButHeartbeatsOf(coordinator_node).kind, MessageKind::kReady);
  EXPECT_TRUE(coordinator_node.Send(MessageKind::kAccepted, {}).has_value());
  EXPECT_TRUE(coordinator_node.Send(MessageKind::kEnd, {}).has_value());
  // The coordinator node closes the connection only once the render node has
  // read the end of the run.
  AwaitReceived(link, coordinator_node);
  coordinator_node.Close();
  EXPECT_EQ(node.End(), RunEnd::kRunEnded);
}

// A render node whose device fails leaves for a problem. The stage's only
// device fails as it renders frame 0. The leave names the frame, and gives the
// error of the device. It holds no figures, and the run fails.
TEST(RenderNodeTest, LeavesForAProblemWhenItsDeviceFails) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Connection& coordinator_node = *pair.coordinator_node;
  transport::Link link{
      .render_node = base::identity::RenderNodeId{2},
      .peer = {},
      .host = base::identity::HostName("render-02"),
      .control = std::move(pair.render_node),
  };
  OpenedBy node(
      link,
      [](const protocol::RunMessage&, contract::pass::ProductPasses&)
          -> std::expected<std::unique_ptr<NodeStage>, base::core::Error> {
        return std::make_unique<IdentifiedStage>(
            contract::provenance::StageIdentity{},
            std::unexpected(base::core::Error(base::core::ErrorCode::kInternal,
                                              "cpu0: out of luck")));
      });
  ASSERT_TRUE(protocol::Send(coordinator_node, OneFrameRun()).has_value());
  ASSERT_EQ(FirstOf(coordinator_node).kind, MessageKind::kReady);
  ASSERT_TRUE(coordinator_node.Send(MessageKind::kAccepted, {}).has_value());
  ASSERT_TRUE(protocol::Send(coordinator_node,
                             protocol::FrameAnnouncement{
                                 .frame = base::quantity::FrameIndex(0),
                                 .time_code = std::nullopt,
                                 .products = {},
                             })
                  .has_value());

  Message leave = FirstOf(coordinator_node);
  while (leave.kind == MessageKind::kHeartbeat ||
         leave.kind == MessageKind::kCommitted) {
    leave = FirstOf(coordinator_node);
  }
  ASSERT_EQ(leave.kind, MessageKind::kBye);
  const auto left = protocol::ReadBye(leave.payload);
  ASSERT_TRUE(left.has_value()) << left.error().message();
  EXPECT_EQ(left->cause, protocol::LeaveCause::kProblem);
  EXPECT_EQ(left->reason, "it failed to render frame 0");
  EXPECT_EQ(left->message, "cpu0: out of luck");
  EXPECT_FALSE(left->figures.has_value());
  // The coordinator node closes the connection of a render node that left.
  coordinator_node.Close();
  EXPECT_EQ(node.End(), RunEnd::kFailed);
}

// A device that waits for passes hands its film over first, and the
// partial film goes at once, whatever T says. The device's feed is still
// open. With T = 10 s, the 2 passes of its zone go as soon as the device
// has rendered them.
TEST(RenderNodeTest, SendsTheFilmOfADeviceThatWaitsForPassesAtOnce) {
  RenderNodeRun run(
      1,
      {.samples = 4, .batch = 1, .pass_time = std::chrono::milliseconds(400)},
      std::chrono::milliseconds(10000));
  run.watch().hands_over_waiting = true;
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kZoneRequest);
  run.Hand(0, 2);

  const std::vector<Film> films = run.FilmsOf(2);

  EXPECT_EQ(PassesOf(films), (std::vector<FilmPasses>{{0, 2}}));
  ExpectMeansOfTheirPasses(films);
  run.Hand(0, 0);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// A film handed over by a waiting device goes, even after the partial film
// before it went. The device says that it waits for passes while a partial
// film of its product frame is due. It hands its film over only once that
// partial film has gone. The partial film that went took nothing of the
// device's film, so the next is due at once. The case goes this way:
//
// 1. The device says that it waits, and holds its film.
// 2. The coordinator node grants the partial film before, and receives it.
// 3. Only then does the device hand its pass over.
// 4. The next partial film is due at once.
TEST(RenderNodeTest, AFilmHandedOverWaitingAfterTheFilmBeforeWentGoesToo) {
  // The gate comes before the run, so it outlives the run.
  Gate hand_over(false);
  RenderNodeRun run(
      1,
      {.samples = 2, .batch = 1, .pass_time = std::chrono::milliseconds(400)},
      std::chrono::milliseconds(10000));
  // Lets the device through before the run ends, whether the test failed
  // or not.
  const struct Opener {
    Gate* gate;
    ~Opener() { gate->Open(); }
  } opener{&hand_over};
  run.watch().hands_over_waiting = true;
  run.watch().waits_for_films = false;
  // The device waits before pass 0, after pass 0, and after pass 1. The
  // third wait is held.
  run.watch().held_wait = 3;
  run.watch().hand_over = &hand_over;
  run.Start();
  ASSERT_EQ(run.NextOf(MessageKind::kZoneRequest, kPatience).kind,
            MessageKind::kZoneRequest);
  // The device waits before pass 0 only if no zone is at hand yet. So the
  // zone goes once the device waits.
  run.AwaitWaits(1);
  run.Hand(0, 1);
  // The device hands pass 0 over as it waits, and the partial film is
  // due.
  ASSERT_EQ(run.NextOf(MessageKind::kFilmReady, kPatience).kind,
            MessageKind::kFilmReady);
  run.Hand(1, 2);
  // The device has rendered pass 1 and says that it waits. It holds its
  // film.
  run.AwaitWaits(3);
  EXPECT_EQ(run.GrantAndReceive(), PassCount(1));
  hand_over.Open();
  // The device hands pass 1 over now. The partial film is due at once,
  // whatever T says.
  ASSERT_EQ(run.NextOf(MessageKind::kFilmReady, kPatience).kind,
            MessageKind::kFilmReady);
  EXPECT_EQ(run.GrantAndReceive(), PassCount(1));
  run.Hand(0, 0);
  EXPECT_EQ(run.End(), RunEnd::kRunEnded);
}

// A render node asked to stop leaves once its partial films are sent. The
// case goes this way:
//
// 1. The feeds hand out no more passes.
// 2. The render node sends the partial film of the 3 passes rendered.
// 3. The render node leaves. It says that it was asked to, and gives its
//    figures of the frame.
// 4. The run ends as left.
TEST(RenderNodeTest, LeavesOnStopOnceItsFilmsAreSent) {
  RenderNodeRun run(
      1,
      {.samples = 10, .batch = 1, .pass_time = std::chrono::milliseconds(100)},
      std::chrono::milliseconds(10000));
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kZoneRequest);
  run.Hand(0, 3);
  run.AwaitRendered(3);
  run.Stop();

  const std::vector<Film> films = run.FilmsOf(3);
  EXPECT_EQ(PassesOf(films), (std::vector<FilmPasses>{{0, 3}}));
  Message leave = run.Next(kPatience);
  while (leave.kind == MessageKind::kHeartbeat ||
         leave.kind == MessageKind::kZoneRequest) {
    leave = run.Next(kPatience);
  }
  ASSERT_EQ(leave.kind, MessageKind::kBye);
  const auto left = protocol::ReadBye(leave.payload);
  ASSERT_TRUE(left.has_value());
  EXPECT_EQ(left->cause, protocol::LeaveCause::kAsked);
  EXPECT_EQ(left->reason, "the coordinator node asked it to stop");
  EXPECT_TRUE(left->message.empty());
  // A clean leave carries the figures of the frame it leaves.
  ASSERT_TRUE(left->figures.has_value());
  EXPECT_EQ(left->figures->frame.Value(), 0U);
  ASSERT_EQ(left->figures->devices.size(), 1U);
  EXPECT_EQ(left->figures->devices.front().name, "cpu0");
  run.Close();
  EXPECT_EQ(run.Ended(), RunEnd::kLeft);
}

// A run that ends while a partial film goes waits for the send to end.
// Only then does it free what the partial film is sent from: the product's
// partial films and render buffers. The thread that sends partial films
// reads them in place. Here the coordinator node closes the connection while
// the partial film's first write is held, as in a send stalled in the
// kernel. The stage is not done with its product until the test releases
// that write.
TEST(RenderNodeTest, ARunThatEndsWhileAFilmGoesWaitsForItsSend) {
  WriteHold hold;
  RenderNodeRun run(
      1,
      {.samples = 4, .batch = 1, .pass_time = std::chrono::milliseconds(400)},
      std::chrono::milliseconds(10000), false, 1, HeldConnectionPair(hold));
  run.watch().hands_over_waiting = true;
  run.Start();
  ASSERT_EQ(run.NextOf(MessageKind::kZoneRequest, kPatience).kind,
            MessageKind::kZoneRequest);
  run.Hand(0, 2);
  // The device waits for passes once it has rendered both, and hands its
  // film over. The partial film is due.
  ASSERT_EQ(run.NextOf(MessageKind::kFilmReady, kPatience).kind,
            MessageKind::kFilmReady);
  hold.Arm();
  ASSERT_TRUE(
      protocol::Send(*run.coordinator_node(),
                     protocol::FilmGrant{.product = ProductFrameOf(0, 0)})
          .has_value());
  ASSERT_TRUE(hold.IsHeldWithin(kPatience)) << "the film was not sent";

  run.Close();
  std::this_thread::sleep_for(kQuiet);
  EXPECT_FALSE(run.watch().finished)
      << "the product's partial films were freed while one was being sent";
  hold.Release();
  EXPECT_EQ(run.Ended(), RunEnd::kCoordinatorNodeLost);
  EXPECT_TRUE(run.watch().finished);
}

// A render node loses a coordinator node silent for kSilence, 5 s of its
// clock. The render node hears nothing, not even a heartbeat, for 6 s. It
// closes the connection, and its run ends with the coordinator node lost.
TEST(RenderNodeTest, LosesACoordinatorNodeSilentForFiveSeconds) {
  RenderNodeRun run(1, {.samples = 4, .batch = 1, .pass_time = {}},
                    std::chrono::milliseconds(1000), /*gated=*/true);
  run.Start();
  ASSERT_EQ(run.Next(kPatience).kind, MessageKind::kZoneRequest);
  run.clock().Advance(std::chrono::milliseconds(6000));

  EXPECT_TRUE(run.AwaitClosed());
  run.gate().Open();
  EXPECT_EQ(run.Ended(), RunEnd::kCoordinatorNodeLost);
}

}  // namespace
}  // namespace umbra::network::service
