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
//    rendering; the end of the run, a closed connection or a request to
//    stop ends the service.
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
// 5. At the end, both connections are closed, and every thread is joined.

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

// One service of a coordinator: the threads of the worker's side.
class Service {
 public:
  // Serves the coordinator of `link` with `devices`, from `host`; all
  // three outlive it.
  Service(cluster::Link& link UMBRA_LIFETIME_CAPTURE_BY_THIS,
          std::span<device::Device* const> devices
              UMBRA_LIFETIME_CAPTURE_BY_THIS,
          std::string_view host UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : link_(link),
        devices_(devices),
        host_(host),
        wanted_(static_cast<std::uint32_t>(
            std::max<std::size_t>(devices.size(), 1))) {}

  // See Serve.
  [[nodiscard]] ServiceEnd Run(const std::function<bool()>& should_stop);

 private:
  // Sends the join: the host and the devices' names.
  [[nodiscard]] std::expected<void, Error> Join();
  // Reads the control connection until the run ends, the connection
  // closes or `should_stop` returns true.
  [[nodiscard]] ServiceEnd Listen(const std::function<bool()>& should_stop);
  // Reads the data connection, committing each change set, until it
  // closes.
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
  // Renders `frame` on every device, their batches taken from `feed`, and
  // gives each device's film, in their order.
  [[nodiscard]] std::expected<std::vector<device::HostFilm>, Error> RenderOn(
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
  // and sends the result.
  void SendFilm(std::uint32_t number, const device::FilmLayout& layout,
                std::span<const device::HostFilm> films) const;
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
  // Whether the service still renders.
  enum class Serving : std::uint8_t {
    // It renders each product that arrives.
    kOn,
    // It has ended: no feed is installed any more.
    kEnded,
  };

  // Guards the feed and serving_.
  std::mutex mutex_;
  // The feed of the product rendering; null between products.
  std::shared_ptr<BlockFeed> feed_ UMBRA_GUARDED_BY(mutex_);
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
  if (Join().has_value()) {
    StartThreads();
    end = Listen(should_stop);
  }
  End();
  return end;
}

void Service::StartThreads() {
  beating_ = std::jthread([this](const std::stop_token& stop) {
    internal::SendHeartbeats(stop, [this] {
      return std::vector<cluster::Connection*>{link_.control.get()};
    });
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

ServiceEnd Service::Listen(const std::function<bool()>& should_stop) {
  while (!should_stop()) {
    const auto received = link_.control->Receive(kPoll);
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
      return ServiceEnd::kCoordinatorLost;
    }
    if (received->status == cluster::ReceiveStatus::kTimedOut) {
      continue;
    }
    switch (received->kind) {
      case MessageKind::kHeartbeat:
        break;
      case MessageKind::kProduct:
        StartProduct(received->payload);
        break;
      case MessageKind::kBlock:
        GiveBlock(received->payload);
        break;
      case MessageKind::kEnd:
        return ServiceEnd::kRunEnded;
      default:
        UMBRA_LOG_WARNING(kCluster,
                          "the coordinator sent a {} message on the control "
                          "connection; ignored",
                          cluster::MessageKindName(received->kind));
        break;
    }
  }
  return ServiceEnd::kStopped;
}

void Service::ReceiveChangeSets() {
  core::ConfigureThreadFloatingPoint();
  while (true) {
    const auto received = link_.data->Receive(kPoll);
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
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
  wanted_.store(feed->wanted());
  if (Release(*feed) == FilmFate::kDropped) {
    return;
  }
  if (!films.has_value()) {
    Fail(films.error().message());
    return;
  }
  UMBRA_LOG_DEBUG(
      kDevice, "render product {}: {} passes in {}", message.product,
      core::FormatCount(feed->taken()),
      core::FormatDuration(std::chrono::steady_clock::now() - start));
  SendFilm(message.product, *layout, *films);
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
  if (serving_ == Serving::kEnded || product_ != number) {
    return nullptr;
  }
  feed_ = feed;
  return feed;
}

std::expected<std::vector<device::HostFilm>, Error> Service::RenderOn(
    const device::FrameParameters& frame, BlockFeed& feed) {
  device::PassCounter passes(frame.samples_per_pixel, feed);
  std::vector<device::HostFilm> films(devices_.size());
  std::vector<device::BatchLog> logs(devices_.size());
  feed.Start();
  if (auto rendered = device::OnEachDevice(
          devices_,
          [&](device::Device& device) {
            const std::size_t index = IndexOf(devices_, device);
            return device.Render(frame, passes, films.at(index),
                                 logs.at(index));
          });
      !rendered.has_value()) {
    return std::unexpected(rendered.error());
  }
  return films;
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
                       std::span<const device::HostFilm> films) const {
  std::vector<float> merged(static_cast<std::size_t>(layout.floats));
  const std::uint64_t passes =
      device::MergeFilms(films, layout, VarsOver(layout, merged));
  const internal::FilmHeader header{
      .product = number,
      .passes = passes,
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
                 const std::function<bool()>& should_stop) {
  Service service(link, devices, host);
  return service.Run(should_stop);
}

}  // namespace umbra::remote
