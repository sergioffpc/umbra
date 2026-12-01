// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a worker serves its coordinator; the worker's part in a run is told
// in include/umbra/remote/worker.h, and the run in
// include/umbra/remote/workers.h.
//
// 1. It sends its join, then starts two threads: one sends a heartbeat
//    every second, the other reads the data connection, and has the
//    devices commit each change set, then answers on the control
//    connection.
// 2. The calling thread reads the control connection: a product starts a
//    thread that renders it; a block goes to the feed of the product
//    rendering; the end of the run, a closed connection, its data
//    connection's reader finding that closed, or kSilence with nothing
//    heard ends the service, and a request to stop has it leave first
//    (step 5).
// 3. A product's thread installs a BlockFeed, which asks for blocks over
//    the control connection, and a PassCounter fed by it, has every device
//    render from it on a host thread of its own, then merges the devices'
//    films in their order and sends the result, or the failure. The feed's
//    last block size is where the next product's feed starts.
// 4. The feed installed is superseded, under the lock, when the next
//    product arrives or the service ends: it is stopped, so the devices
//    finish the batch they hold and take no more, and released, so the
//    product's thread sends no film of it. Only then does the reader of
//    the control connection join that thread, which never waits for a
//    block the reader would have to deliver. A product's thread that comes
//    to install its feed once the service has ended, or a later product
//    has arrived, renders nothing.
// 5. To leave, the reader of the control connection marks the service as
//    leaving, under the lock, so that no product's thread installs a feed
//    after, and has the feed in use leave: its devices take nothing more.
//    It joins the product's thread, which sends the film of the passes
//    taken, as its feed is still in use. It then sends the leave, with the
//    product of the feed installed last, kept after it is released since
//    the coordinator may still render that product, its passes taken and
//    the rest of its blocks, and reads the control connection, dropping
//    what comes, until the coordinator's answer or the connection's close,
//    however long: the coordinator answers once it has read the film, so
//    that the close, which resets the connection when bytes sent to the
//    worker are unread, drops nothing it still needs. A second signal ends
//    the wait, and the worker, at once.
// 6. At the end, both connections are closed, and every thread is joined.

#include "umbra/remote/worker.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "change_set_wire.h"
#include "messages.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/floating_point.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/device_threads.h"
#include "umbra/device/film.h"
#include "umbra/remote/blocks.h"
#include "umbra/remote/films.h"
#include "umbra/remote/liveness.h"
#include "wire.h"

namespace umbra::remote {

namespace {

using cluster::MessageKind;
using core::Error;
using internal::kPoll;

// The position of `device` among `devices`.
std::size_t IndexOf(std::span<device::Device* const> devices,
                    const device::Device& device) {
  return static_cast<std::size_t>(std::ranges::distance(
      devices.begin(), std::ranges::find(devices, &device)));
}

// What becomes of the film of a product once its devices have rendered.
enum class FilmFate : std::uint8_t {
  // Its feed was still in use: the coordinator waits for the film.
  kSent,
  // Its feed was superseded, by the next product or the end of the
  // service: nobody waits for the film.
  kDropped,
};

// What the devices made of a product, in their order: each one's film, and
// its time rendering the product's batches.
struct DeviceFilms {
  std::vector<device::HostFilm> films;
  std::vector<std::chrono::nanoseconds> rendering;
};

// The batches a device's log keeps on a worker. The worker reads only the
// log's time, which sums every batch whether kept or not, so one record is
// enough to turn the timing on; its size never follows the samples per
// pixel, a number from the network, which could otherwise ask a log of
// 2^32 records of each device.
constexpr std::size_t kLoggedBatches = 1;

// One service of a coordinator: the threads of the worker's side.
class Service {
 public:
  // Serves the coordinator of `link` with `devices`, from `host`, timing
  // its silence by `clock`; all four outlive it.
  Service(cluster::Link& link UMBRA_LIFETIME_CAPTURE_BY_THIS,
          std::span<device::Device* const> devices
              UMBRA_LIFETIME_CAPTURE_BY_THIS,
          std::string_view host UMBRA_LIFETIME_CAPTURE_BY_THIS,
          const Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : link_(link),
        devices_(devices),
        host_(host),
        clock_(&clock),
        wanted_(static_cast<std::uint32_t>(
            std::max<std::size_t>(devices.size(), 1))) {}

  // See Serve.
  [[nodiscard]] ServiceEnd Run(const std::function<bool()>& should_stop);

 private:
  // Sends the join: the host and the devices' names.
  [[nodiscard]] std::expected<void, Error> Join();
  // Reads the control connection until the run ends, a connection closes,
  // the coordinator is silent for kSilence by `silence`, or `should_stop`
  // returns true, when it leaves the run.
  [[nodiscard]] ServiceEnd Listen(const std::function<bool()>& should_stop,
                                  SilenceWatch& silence);
  // What a read of the control connection meant for the run.
  enum class Answered : std::uint8_t {
    // It goes on.
    kRunGoesOn,
    // The coordinator ended it.
    kRunEnded,
    // Nothing was waiting, and nothing was heard for kSilence: the
    // coordinator is gone.
    kSilent,
  };

  // Acts on `received`, a read of the control connection that found a
  // message or none, the coordinator's silence timed by `silence`.
  [[nodiscard]] Answered Take(const cluster::Received& received,
                              SilenceWatch& silence) UMBRA_EXCLUDES(mutex_);
  // Acts on `received`, a message of the control connection.
  [[nodiscard]] Answered Handle(const cluster::Received& received)
      UMBRA_EXCLUDES(mutex_);
  // Leaves the run: its devices finish their batches, the film of the
  // passes they rendered goes out, then the leave, with the passes
  // returned; waits for the coordinator's answer.
  void Leave() UMBRA_EXCLUDES(mutex_);
  // Reads the control connection, dropping what arrives, until the
  // coordinator answers the leave or the connection closes.
  void AwaitLeaveAnswer() const;
  // Reads the data connection, committing each change set, until it
  // closes, which it records in data_link_.
  void ReceiveChangeSets();
  // Has every device commit the change set of `payload`, and answers.
  void Commit(std::span<const std::byte> payload);
  // Starts rendering the product of `payload` on a thread of its own.
  void StartProduct(std::span<const std::byte> payload);
  // Renders the product of `message` on every device, and sends the film.
  void RenderProduct(const internal::ProductMessage& message)
      UMBRA_EXCLUDES(mutex_);
  // A feed of product `number`'s blocks, installed as the feed in use;
  // null once the service has ended or a later product has arrived, when
  // nothing is to render.
  [[nodiscard]] std::shared_ptr<BlockFeed> Install(std::uint32_t number)
      UMBRA_EXCLUDES(mutex_);
  // Renders `frame` on every device, their batches taken from `feed` and
  // recorded, and gives each device's film and render time.
  [[nodiscard]] std::expected<DeviceFilms, Error> RenderOn(
      const device::FrameParameters& frame, BlockFeed& feed);
  // Uninstalls `feed`, when it is still the feed in use, and says whether
  // its product's film is still wanted: only when it was.
  [[nodiscard]] FilmFate Release(const BlockFeed& feed) UMBRA_EXCLUDES(mutex_);
  // Starts the threads that send heartbeats and commit change sets.
  void StartThreads();
  // Ends the service: no feed installed any more, the connections closed,
  // every thread joined.
  void End() UMBRA_EXCLUDES(mutex_);
  // Stops and uninstalls the feed in use, if any: its devices take no
  // more, and its film is not sent.
  void Supersede() UMBRA_REQUIRES(mutex_);
  // Merges the devices' `films` of product `number`, laid out as `layout`,
  // and sends the result, with `work`, the time its devices rendered it,
  // and their times rendering its batches.
  void SendFilm(std::uint32_t number, const device::FilmLayout& layout,
                const DeviceFilms& films, std::chrono::nanoseconds work) const;
  // Gives the block of `payload` to the feed of its product.
  void GiveBlock(std::span<const std::byte> payload) UMBRA_EXCLUDES(mutex_);
  // Tells the coordinator `message` failed, and logs it.
  void Fail(std::string_view message) const;

  // The two connections.
  cluster::Link& link_;
  // The devices, in the order their films merge.
  std::span<device::Device* const> devices_;
  // The machine's name.
  std::string_view host_;
  // What the coordinator's silence is timed by; never null.
  const Clock* clock_;
  // Whether the data connection is still open, as its reader found it.
  enum class DataLink : std::uint8_t {
    // Open.
    kOpen,
    // Closed or failed: the coordinator is gone.
    kClosed,
  };

  // See DataLink; written by the data connection's reader, read by the
  // control connection's.
  std::atomic<DataLink> data_link_{DataLink::kOpen};
  // Whether the service still renders.
  enum class Serving : std::uint8_t {
    // It renders each product that arrives.
    kOn,
    // It leaves: no feed is installed any more, and the one in use renders
    // no more batches.
    kLeaving,
    // It has ended: no feed is installed any more.
    kEnded,
  };

  // Guards the feed and serving_.
  std::mutex mutex_;
  // The feed of the product rendering; null between products.
  std::shared_ptr<BlockFeed> feed_ UMBRA_GUARDED_BY(mutex_);
  // A feed and the number of its product.
  struct NumberedFeed {
    // The feed; null before the first.
    std::shared_ptr<BlockFeed> feed;
    // The number of its product.
    std::uint32_t product = 0;
  };

  // The feed installed last, kept once released: what a leave reports,
  // since the coordinator may still be rendering its product after this
  // worker's part of it is done.
  NumberedFeed last_feed_ UMBRA_GUARDED_BY(mutex_);
  // The number of the product that arrived last: the only one whose feed
  // may be installed, and whose blocks go to it.
  std::uint32_t product_ UMBRA_GUARDED_BY(mutex_) = 0;
  // See Serving.
  Serving serving_ UMBRA_GUARDED_BY(mutex_) = Serving::kOn;
  // The block size the next product's feed asks for first: one pass per
  // device until a feed has measured the devices' rate.
  std::atomic<std::uint32_t> wanted_;
  // The threads; joined by Run before it returns.
  std::jthread beating_;
  std::jthread receiving_;
  std::jthread rendering_;
};

ServiceEnd Service::Run(const std::function<bool()>& should_stop) {
  ServiceEnd end = ServiceEnd::kCoordinatorLost;
  // The coordinator's silence counts from before the join, which it
  // answers with nothing but heartbeats until the first commit.
  SilenceWatch silence(*clock_);
  if (Join().has_value()) {
    StartThreads();
    end = Listen(should_stop, silence);
  }
  End();
  return end;
}

void Service::StartThreads() {
  beating_ = std::jthread([this](const std::stop_token& stop) {
    internal::SendHeartbeats(
        stop,
        [this] {
          return std::vector<cluster::Connection*>{link_.control.get()};
        },
        *clock_);
  });
  receiving_ = std::jthread([this] { ReceiveChangeSets(); });
}

void Service::End() {
  {
    const std::scoped_lock lock(mutex_);
    serving_ = Serving::kEnded;
    Supersede();
  }
  link_.control->Close();
  link_.data->Close();
  for (std::jthread* thread : {&beating_, &receiving_, &rendering_}) {
    thread->request_stop();
    if (thread->joinable()) {
      thread->join();
    }
  }
}

std::expected<void, Error> Service::Join() {
  internal::JoinMessage join{.host = std::string(host_), .devices = {}};
  for (const device::Device* device : devices_) {
    join.devices.emplace_back(device->name());
  }
  internal::WireWriter out;
  internal::WriteJoin(join, out);
  return internal::SendWritten(*link_.control, MessageKind::kJoin, out);
}

ServiceEnd Service::Listen(const std::function<bool()>& should_stop,
                           SilenceWatch& silence) {
  while (true) {
    if (should_stop()) {
      Leave();
      return ServiceEnd::kLeft;
    }
    const auto received = link_.control->Receive(kPoll);
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed ||
        data_link_.load() == DataLink::kClosed) {
      return ServiceEnd::kCoordinatorLost;
    }
    switch (Take(*received, silence)) {
      case Answered::kRunGoesOn:
        break;
      case Answered::kRunEnded:
        return ServiceEnd::kRunEnded;
      case Answered::kSilent:
        return ServiceEnd::kCoordinatorLost;
    }
  }
}

Service::Answered Service::Take(const cluster::Received& received,
                                SilenceWatch& silence) {
  // Judged only once nothing is waiting: see liveness.h.
  if (received.status == cluster::ReceiveStatus::kTimedOut) {
    if (!silence.IsLong()) {
      return Answered::kRunGoesOn;
    }
    UMBRA_LOG_WARNING(kCluster, "The coordinator sent nothing for {}",
                      core::FormatDuration(kSilence));
    return Answered::kSilent;
  }
  silence.Heard();
  return Handle(received);
}

Service::Answered Service::Handle(const cluster::Received& received) {
  switch (received.kind) {
    case MessageKind::kHeartbeat:
      break;
    case MessageKind::kProduct:
      StartProduct(received.payload);
      break;
    case MessageKind::kBlock:
      GiveBlock(received.payload);
      break;
    case MessageKind::kEnd:
      return Answered::kRunEnded;
    default:
      UMBRA_LOG_WARNING(kCluster,
                        "the coordinator sent a {} message on the control "
                        "connection; ignored",
                        cluster::MessageKindName(received.kind));
      break;
  }
  return Answered::kRunGoesOn;
}

void Service::Leave() {
  // The feed of the last product it rendered, in use or done: its passes
  // taken are those of its film. Without one, it rendered nothing of the
  // product that arrived last.
  std::shared_ptr<BlockFeed> feed;
  std::uint32_t product = 0;
  {
    const std::scoped_lock lock(mutex_);
    serving_ = Serving::kLeaving;
    feed = last_feed_.feed;
    product = feed != nullptr ? last_feed_.product : product_;
    if (feed_ != nullptr) {
      feed_->Leave();
    }
  }
  UMBRA_LOG_INFO(kCluster,
                 "Leaving the run: the devices finish the batches they "
                 "hold; interrupt again to end at once");
  // The product's thread sends the film of the passes taken, its feed
  // still being the one in use.
  if (rendering_.joinable()) {
    rendering_.join();
  }
  internal::LeaveMessage leave{.product = product, .taken = 0, .returned = {}};
  if (feed != nullptr) {
    leave.taken = feed->taken();
    leave.returned = feed->Held();
  }
  internal::WireWriter out;
  internal::WriteLeave(leave, out);
  if (auto sent =
          internal::SendWritten(*link_.control, MessageKind::kLeave, out);
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "the leave not sent: {}", sent.error().message());
    return;
  }
  AwaitLeaveAnswer();
}

void Service::AwaitLeaveAnswer() const {
  while (true) {
    const auto received = link_.control->Receive(kPoll);
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed ||
        (received->status == cluster::ReceiveStatus::kMessage &&
         received->kind == MessageKind::kEnd)) {
      return;
    }
  }
}

void Service::ReceiveChangeSets() {
  core::ConfigureThreadFloatingPoint();
  while (true) {
    const auto received = link_.data->Receive(kPoll);
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
      data_link_.store(DataLink::kClosed);
      return;
    }
    if (received->status == cluster::ReceiveStatus::kTimedOut) {
      continue;
    }
    if (received->kind != MessageKind::kChangeSet) {
      Fail(
          std::format("the coordinator sent a {} message on the data "
                      "connection",
                      cluster::MessageKindName(received->kind)));
      continue;
    }
    Commit(received->payload);
  }
}

void Service::Commit(std::span<const std::byte> payload) {
  const auto start = std::chrono::steady_clock::now();
  const auto changes = internal::ReadChangeSet(payload);
  if (!changes.has_value()) {
    Fail(changes.error().message());
    return;
  }
  const device::ChangeSet& view = changes->view();
  if (auto committed = device::OnEachDevice(
          devices_,
          [&view](device::Device& device) { return device.Commit(view); });
      !committed.has_value()) {
    Fail(committed.error().message());
    return;
  }
  internal::CommittedMessage answer{
      .work = std::chrono::steady_clock::now() - start,
      .held_bytes = 0,
  };
  for (const device::Device* device : devices_) {
    answer.held_bytes += device->last_commit().held_bytes;
  }
  UMBRA_LOG_DEBUG(kDevice, "commit: {} held, in {}",
                  core::FormatBytes(answer.held_bytes),
                  core::FormatDuration(answer.work));
  internal::WireWriter out;
  internal::WriteCommitted(answer, out);
  if (auto sent =
          internal::SendWritten(*link_.control, MessageKind::kCommitted, out);
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "the commit's answer not sent: {}",
                    sent.error().message());
  }
}

void Service::StartProduct(std::span<const std::byte> payload) {
  auto message = internal::ReadProduct(payload);
  if (!message.has_value()) {
    Fail(message.error().message());
    return;
  }
  // A new product ends the one before, whose film the coordinator no longer
  // waits for: its devices stop taking, so its thread ends without a block
  // from this thread.
  {
    const std::scoped_lock lock(mutex_);
    Supersede();
    product_ = message->product;
  }
  if (rendering_.joinable()) {
    rendering_.join();
  }
  rendering_ = std::jthread([this, product = std::move(*message)] {
    core::ConfigureThreadFloatingPoint();
    RenderProduct(product);
  });
}

void Service::RenderProduct(const internal::ProductMessage& message) {
  device::FrameParameters frame = message.frame;
  frame.vars = message.vars;
  frame.mirroring = device::FilmMirroring::kAtTheEnd;
  const std::optional<device::FilmLayout> layout = device::PlanFilm(frame);
  if (!layout.has_value()) {
    Fail(std::format("product {} has more vars than a film holds",
                     message.product));
    return;
  }
  const std::shared_ptr<BlockFeed> feed = Install(message.product);
  if (feed == nullptr) {
    return;
  }
  const auto start = std::chrono::steady_clock::now();
  const auto films = RenderOn(frame, *feed);
  const auto work = std::chrono::steady_clock::now() - start;
  wanted_.store(feed->wanted());
  if (Release(*feed) == FilmFate::kDropped) {
    return;
  }
  if (!films.has_value()) {
    Fail(films.error().message());
    return;
  }
  UMBRA_LOG_DEBUG(kDevice, "render product {}: {} passes in {}",
                  message.product, core::FormatCount(feed->taken()),
                  core::FormatDuration(work));
  SendFilm(message.product, *layout, *films, work);
}

std::shared_ptr<BlockFeed> Service::Install(std::uint32_t number) {
  cluster::Connection& control = *link_.control;
  auto feed = std::make_shared<BlockFeed>(
      wanted_.load(),
      [&control, number](std::uint32_t wanted, std::uint64_t taken) {
        internal::WireWriter out;
        internal::WriteBlockRequest(
            {.product = number, .wanted = wanted, .taken = taken}, out);
        if (auto sent =
                internal::SendWritten(control, MessageKind::kBlockRequest, out);
            !sent.has_value()) {
          UMBRA_LOG_DEBUG(kCluster, "a block request not sent: {}",
                          sent.error().message());
        }
      });
  const std::scoped_lock lock(mutex_);
  if (serving_ != Serving::kOn || product_ != number) {
    return nullptr;
  }
  feed_ = feed;
  last_feed_ = {.feed = feed, .product = number};
  return feed;
}

std::expected<DeviceFilms, Error> Service::RenderOn(
    const device::FrameParameters& frame, BlockFeed& feed) {
  device::PassCounter passes(frame.samples_per_pixel, feed);
  DeviceFilms out{
      .films = std::vector<device::HostFilm>(devices_.size()),
      .rendering = {},
  };
  // Each batch is timed, so that a device's render time leaves out its
  // waits for blocks: a worker's device that finds none waits until the
  // product ends. It costs two reads of the clock a batch.
  std::vector<device::BatchLog> logs;
  logs.reserve(devices_.size());
  for (std::size_t index = 0; index < devices_.size(); ++index) {
    logs.emplace_back(kLoggedBatches);
  }
  feed.Start();
  if (auto rendered = device::OnEachDevice(
          devices_,
          [&](device::Device& device) {
            const std::size_t index = IndexOf(devices_, device);
            return device.Render(frame, passes, out.films.at(index),
                                 logs.at(index));
          });
      !rendered.has_value()) {
    return std::unexpected(rendered.error());
  }
  out.rendering.reserve(logs.size());
  for (const device::BatchLog& log : logs) {
    out.rendering.push_back(
        std::chrono::duration_cast<std::chrono::nanoseconds>(log.time()));
  }
  return out;
}

FilmFate Service::Release(const BlockFeed& feed) {
  const std::scoped_lock lock(mutex_);
  if (feed_.get() != &feed) {
    return FilmFate::kDropped;
  }
  feed_.reset();
  return FilmFate::kSent;
}

void Service::Supersede() {
  if (feed_ != nullptr) {
    feed_->Stop();
    feed_.reset();
  }
}

void Service::SendFilm(std::uint32_t number, const device::FilmLayout& layout,
                       const DeviceFilms& films,
                       std::chrono::nanoseconds work) const {
  std::vector<float> merged(static_cast<std::size_t>(layout.floats));
  const std::uint64_t passes =
      device::MergeFilms(films.films, layout, VarsOver(layout, merged));
  const internal::FilmHeader header{
      .product = number,
      .passes = passes,
      .work = work,
      .rendering = films.rendering,
      .floats = passes > 0 ? layout.floats : 0,
  };
  internal::WireWriter out;
  internal::WriteFilm(
      header,
      passes > 0 ? std::span<const float>(merged) : std::span<const float>(),
      out);
  if (auto sent = internal::SendWritten(*link_.data, MessageKind::kFilm, out);
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "the film of product {} not sent: {}", number,
                    sent.error().message());
  }
}

void Service::GiveBlock(std::span<const std::byte> payload) {
  const auto block = internal::ReadBlock(payload);
  if (!block.has_value()) {
    Fail(block.error().message());
    return;
  }
  const std::scoped_lock lock(mutex_);
  if (feed_ != nullptr && product_ == block->product) {
    feed_->Give(block->block);
  }
}

void Service::Fail(std::string_view message) const {
  UMBRA_LOG_ERROR(kCluster, "{}", message);
  internal::WireWriter out;
  internal::WriteFailure(message, out);
  if (auto sent =
          internal::SendWritten(*link_.control, MessageKind::kFailure, out);
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "the failure not sent: {}",
                    sent.error().message());
  }
}

}  // namespace

ServiceEnd Serve(cluster::Link& link, std::span<device::Device* const> devices,
                 std::string_view host,
                 const std::function<bool()>& should_stop, const Clock& clock) {
  Service service(link, devices, host, clock);
  return service.Run(should_stop);
}

}  // namespace umbra::remote
