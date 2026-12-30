// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node serves the frames of a run, and sends its heartbeat.
// src/network/service/frame_service.h says what the service is, and what its
// threads do. Within the render node's run, it takes steps 2, 3, 7 and 8 of
// src/network/service/render_node.cc.
//
// How the calling thread and the frame's thread work together:
//
// 1. The calling thread waits at most kPoll for one message, and acts on it at
//    once. It adds each frame announced to a list, under the service's lock,
//    and wakes the frame's thread.
// 2. The frame's thread takes the frames from the list in order. When the
//    frames are done with, because the render node leaves or because one
//    failed, it says so in the service's state.
// 3. The calling thread reads that state after each receive, and then ends the
//    run.

#include "frame_service.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "frame_feeds.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/machine/wait_sampler.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/thread/thread_setup.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/peak_rss.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/named_figures.h"
#include "umbra/network/protocol/product_view.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/service/outbox.h"
#include "umbra/network/service/render_node.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {
namespace {

using ::umbra::network::transport::MessageKind;
using ::umbra::network::transport::ReceiveStatus;

// The products of `paths`, as a log line names them.
std::string ListOf(std::span<const std::string> paths) {
  std::string list;
  for (const std::string& path : paths) {
    list += list.empty() ? path : ", " + path;
  }
  return list.empty() ? "none" : list;
}

// A device's render of a product, `rendered`, as kFigures carries it.
protocol::DeviceProductFigures ProductFiguresOf(
    const contract::metric::DeviceRenderStatistics& rendered) {
  return {
      .passes = rendered.passes,
      .batches = rendered.batches,
      .batch_time = rendered.batch_time,
      .time = rendered.time,
      .waiting = rendered.waiting,
      .dropped_samples = rendered.dropped_samples,
      .rays = rendered.rays,
  };
}

// Puts the live figures of `node`'s devices, on `host`, on the process's
// board. They go under the id of no render node: they are the process's
// own.
void PostOwnDevices(const RenderNode& node,
                    const base::identity::HostName& host,
                    std::span<const base::machine::LiveFigures> figures) {
  base::machine::PostLiveDevices(
      base::identity::kNoRenderNode, host,
      protocol::NamedFiguresOf(node.devices, figures),
      std::chrono::steady_clock::now());
}

// The heartbeat of `sources` at `now`. It holds the time the process's wait
// sampler has caught so far. Until the render node is ready, it holds
// nothing else, but the time its devices have spent on their programs while
// they compile. From then on it says how far the feeds are and what each
// device says of itself, and the devices' figures go on the process's board.
protocol::NodeHeartbeat HeartbeatOf(const BeatSources& sources,
                                    std::chrono::steady_clock::time_point now)
    UMBRA_REQUIRES(sources.ready) {
  protocol::NodeHeartbeat heartbeat;
  if (sources.compiling.has_value()) {
    heartbeat.compiling = protocol::NodeCompile{
        .devices = sources.compiling->devices,
        .time = std::chrono::duration_cast<std::chrono::nanoseconds>(
            now - sources.compiling->since),
    };
  }
  if (const NodeStage* const stage = sources.stage; stage != nullptr) {
    heartbeat = sources.feeds->Heartbeat();
    heartbeat.devices = stage->LiveFigures();
    PostOwnDevices(*sources.node, *sources.host, heartbeat.devices);
  }
  if (const std::optional<base::machine::SampledWaits> waits =
          base::machine::ProcessWaitSampler().Read();
      waits.has_value()) {
    heartbeat.sampled_disk = waits->disk;
    heartbeat.sampled_network = waits->network;
  }
  return heartbeat;
}

// Posts the heartbeat of `sources` at `now` through `outbox`. It builds and
// posts the heartbeat in one hold of `sources.ready`, so that kReady never
// passes a heartbeat built before it.
void PostHeartbeat(Outbox& outbox, const BeatSources& sources,
                   std::chrono::steady_clock::time_point now)
    UMBRA_EXCLUDES(sources.ready) {
  const std::scoped_lock lock(sources.ready);
  outbox.Post([heartbeat = HeartbeatOf(sources, now)](
                  transport::Connection& connection) {
    return protocol::Send(connection, heartbeat);
  });
}

// Returns the bytes of `rss` that no figure counts: `rss` less the host
// copies, `host_copy`, and the bytes the CPU devices of `devices` hold. A
// GPU's bytes are not in the RSS, so they are not taken out. `node` gives
// each device's kind, in the order of `devices`. It is 0 when the figures
// count more than `rss`, or when `rss` is unknown.
base::quantity::Bytes UncountedBytes(
    base::quantity::Bytes rss, base::quantity::Bytes host_copy,
    const RenderNode& node, std::span<const protocol::DeviceFigures> devices) {
  base::quantity::Bytes counted = host_copy;
  for (std::size_t index = 0; const protocol::DeviceFigures& device : devices) {
    if (index < node.devices.size() &&
        node.devices.at(index).kind == contract::metric::DeviceKind::kCpu) {
      counted += device.commit.held_bytes;
    }
    ++index;
  }
  return rss > counted ? rss - counted : base::quantity::Bytes();
}

}  // namespace

void Beat(const std::stop_token& stop, Outbox& outbox,
          const BeatSources& sources, const protocol::Clock& clock) {
  base::thread::ConfigureThread("heartbeat");
  // An interruptible sleep. It wakes every kPoll to read the clock, which
  // may be a test's own, or at once when `stop` is requested. Only this
  // thread takes `sleeping`. So `sleeping` has no order to keep with the
  // locks that a heartbeat takes while the thread holds it.
  std::mutex sleeping;
  std::condition_variable_any wake;
  std::unique_lock lock(sleeping);
  auto next = clock() + protocol::kHeartbeatInterval;
  while (!wake.wait_for(lock, stop, kPoll, [] { return false; }) &&
         !stop.stop_requested()) {
    const auto now = clock();
    if (now < next) {
      continue;
    }
    PostHeartbeat(outbox, sources, now);
    next = clock() + protocol::kHeartbeatInterval;
  }
  // The run's devices render no more.
  base::machine::ForgetLiveDevices(base::identity::kNoRenderNode);
}

bool IsSilent(transport::Connection& connection, ReceiveStatus status,
              protocol::SilenceWatch& silence) {
  if (status == ReceiveStatus::kMessage) {
    silence.Heard();
    return false;
  }
  if (!silence.IsLong()) {
    return false;
  }
  UMBRA_LOG_WARNING(kCluster,
                    "Lost the coordinator node: it was silent for {} s",
                    protocol::kSilence.count());
  connection.Close();
  return true;
}

void AwaitCoordinatorNodeClose(transport::Connection& connection) {
  const auto until = std::chrono::steady_clock::now() + protocol::kSilence;
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(kPoll);
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      return;
    }
  }
  connection.Close();
}

RunEnd FrameService::Run() {
  rendering_.emplace([this] {
    base::thread::ConfigureThread("frame");
    Frames();
  });
  while (true) {
    if (const auto ended = Step()) {
      return End(*ended);
    }
  }
}

std::optional<RunEnd> FrameService::Step() {
  if (leave_.stop_requested()) {
    StartLeaving(std::string(kAskedToStop));
  }
  const auto received = connection_->Receive(kPoll);
  if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
    if (const auto left = Left()) {
      return left;
    }
    UMBRA_LOG_WARNING(kCluster, "Lost the coordinator node");
    return RunEnd::kCoordinatorNodeLost;
  }
  const std::optional<RunEnd> left = Left();
  if (!left.has_value() && IsSilent(*connection_, received->status, silence_)) {
    return RunEnd::kCoordinatorNodeLost;
  }
  if (received->status == ReceiveStatus::kMessage && !left.has_value()) {
    if (const auto ended = Handle(received->kind, received->payload)) {
      return ended;
    }
  }
  if (!left.has_value()) {
    std::this_thread::yield();
    return std::nullopt;
  }
  return AwaitClose(*left);
}

std::optional<RunEnd> FrameService::AwaitClose(RunEnd left) {
  const auto now = std::chrono::steady_clock::now();
  if (!left_at_.has_value()) {
    left_at_ = now;
  } else if (now - *left_at_ > protocol::kSilence) {
    connection_->Close();
    return left;
  }
  return std::nullopt;
}

std::optional<RunEnd> FrameService::Left() const {
  switch (State()) {
    case FrameState::kRendering:
      return std::nullopt;
    case FrameState::kLeft:
      return RunEnd::kLeft;
    case FrameState::kFailed:
      return RunEnd::kFailed;
  }
  UMBRA_UNREACHABLE("a FrameState is one of its enumerators");
}

void FrameService::StartLeaving(std::string reason) {
  {
    const std::scoped_lock lock(mutex_);
    if (leaving_.has_value()) {
      return;
    }
    UMBRA_LOG_INFO(kCluster, "Leaving the run: {}", reason);
    leaving_ = std::move(reason);
  }
  feeds_->Leave();
  changed_.notify_all();
}

std::optional<RunEnd> FrameService::Handle(MessageKind kind,
                                           std::span<const std::byte> payload) {
  switch (kind) {
    case MessageKind::kZone:
      if (const auto taken = protocol::ReadHandedZone(payload);
          taken.has_value()) {
        feeds_->Give(*taken);
      }
      return std::nullopt;
    case MessageKind::kFilmSend:
      if (const auto grant = protocol::ReadFilmGrant(payload);
          grant.has_value()) {
        feeds_->Grant(grant->product);
      }
      return std::nullopt;
    case MessageKind::kFrame:
      return Announced(payload);
    case MessageKind::kLearn:
      if (const auto round = protocol::ReadLearn(payload); round.has_value()) {
        feeds_->Learn(*round);
      }
      return std::nullopt;
    case MessageKind::kField:
      return FieldChunk(payload);
    case MessageKind::kStop:
      StartLeaving("the coordinator node asked it to stop");
      return std::nullopt;
    case MessageKind::kHeartbeat:
      // The heartbeat says only that the coordinator node is there.
      return std::nullopt;
    case MessageKind::kEnd:
      return RunEnd::kRunEnded;
    default:
      UMBRA_LOG_DEBUG(kCluster, "a {} message ignored",
                      transport::MessageKindName(kind));
      return std::nullopt;
  }
}

std::optional<RunEnd> FrameService::Announced(
    std::span<const std::byte> payload) {
  auto frame = protocol::ReadFrame(payload);
  if (!frame.has_value() ||
      std::max(frame->frame, frame->next.value_or(frame->frame)).Position() >=
          run_->time_codes.size()) {
    UMBRA_LOG_WARNING(kCluster, "A malformed frame from the coordinator node");
    connection_->Close();
    return RunEnd::kFailed;
  }
  feeds_->Announced(frame->frame, frame->guiding);
  {
    const std::scoped_lock lock(mutex_);
    announced_.push_back(*std::move(frame));
  }
  changed_.notify_all();
  return std::nullopt;
}

std::optional<RunEnd> FrameService::FieldChunk(
    std::span<const std::byte> payload) {
  auto chunk = protocol::ReadField(payload);
  auto whole = chunk.has_value() ? field_.Add(*std::move(chunk))
                                 : std::unexpected(std::move(chunk.error()));
  if (!whole.has_value()) {
    UMBRA_LOG_WARNING(kCluster,
                      "A malformed field from the coordinator node: {}",
                      whole.error().message());
    connection_->Close();
    return RunEnd::kFailed;
  }
  if (whole->has_value()) {
    feeds_->Field(**std::move(whole));
  }
  return std::nullopt;
}

std::optional<protocol::FrameAnnouncement> FrameService::NextAnnounced() {
  const std::scoped_lock lock(mutex_);
  while (announced_.empty() && ended_ == Ended::kNo && !leaving_.has_value()) {
    changed_.wait(mutex_);
  }
  if (announced_.empty() || leaving_.has_value()) {
    return std::nullopt;
  }
  protocol::FrameAnnouncement next = std::move(announced_.front());
  announced_.erase(announced_.begin());
  return next;
}

void FrameService::Frames() {
  auto announced = NextAnnounced();
  if (!announced.has_value()) {
    SayLeaving(std::nullopt);
    return;
  }
  // The products of the frame synced next, or why its sync failed.
  std::expected<std::vector<std::string>, base::core::Error> synced =
      Sync(announced->frame);
  while (true) {
    if (!IsRenderable(*announced, synced)) {
      return;
    }
    const base::quantity::FrameIndex number = announced->frame;
    const std::optional<base::quantity::FrameIndex> next = announced->next;
    if (auto rendered = Render(*announced); !rendered.has_value()) {
      LeaveFailed(std::format("it failed to render frame {}", number),
                  std::string(rendered.error().message()));
      return;
    }
    announced = AwaitNextReporting(number);
    if (!announced.has_value()) {
      return;
    }
    if (announced->frame != next) {
      Fail(
          std::format("Frame {} announced after frame {}, not the frame that "
                      "was synced ahead",
                      announced->frame, number));
      return;
    }
    synced = std::move(next_);
  }
}

std::optional<protocol::FrameAnnouncement> FrameService::AwaitNextReporting(
    base::quantity::FrameIndex number) {
  const auto finished = std::chrono::steady_clock::now();
  std::optional<protocol::FrameAnnouncement> announced = NextAnnounced();
  protocol::RenderNodeFigures figures =
      FiguresOf(number, std::chrono::steady_clock::now() - finished);
  if (announced.has_value() || !IsLeaving()) {
    PostFigures(std::move(figures));
  } else {
    SayLeaving(std::move(figures));
  }
  return announced;
}

bool FrameService::IsRenderable(
    const protocol::FrameAnnouncement& announced,
    const std::expected<std::vector<std::string>, base::core::Error>& synced) {
  if (!synced.has_value()) {
    LeaveFailed(std::format("it failed to sync frame {}", announced.frame),
                std::string(synced.error().message()));
    return false;
  }
  if (*synced != announced.products) {
    Leave(std::format(
        "frame {}'s products differ: the render node evaluates {}, the "
        "coordinator node announced {}",
        announced.frame, ListOf(*synced), ListOf(announced.products)));
    return false;
  }
  return true;
}

std::expected<std::vector<std::string>, base::core::Error> FrameService::Sync(
    base::quantity::FrameIndex number) {
  feeds_->Prepare(number);
  next_span_.emplace();
  return stage_->SyncFrame(number, run_->time_codes.at(number.Position()));
}

protocol::RenderNodeFigures FrameService::FiguresOf(
    base::quantity::FrameIndex number,
    std::chrono::steady_clock::duration tail) {
  const contract::metric::FrameStatistics stage = stage_->FrameFigures();
  protocol::RenderNodeFigures figures;
  figures.frame = number;
  if (load_ == Load::kToSend) {
    figures.load = stage_->LoadFigures();
    figures.compile = compile_;
    load_ = Load::kSent;
  }
  figures.sync = stage.sync;
  figures.commit = stage.commit.time;
  for (base::quantity::DeviceIndex index;
       index.Position() < node_->devices.size(); ++index) {
    figures.devices.push_back(
        DeviceFiguresOf(stage, index, contract::metric::PhaseTime(tail)));
  }
  figures.film_wait = feeds_->film_wait();
  if (const auto link = connection_->link(); link.has_value()) {
    figures.send_buffer_ceiling = link->send_buffer_ceiling;
  }
  if (span_.has_value()) {
    figures.time = std::chrono::steady_clock::now() - span_->start;
    figures.system = span_->meter.Read();
  }
  figures.peak_rss_bytes = contract::metric::PeakRssBytes();
  figures.rss_bytes = stage.commit.rss_bytes;
  figures.uncounted_bytes = UncountedBytes(
      figures.rss_bytes, stage.sync.host_copy_bytes, *node_, figures.devices);
  figures.scene_file_system = base::machine::FileSystemOf(run_->scene);
  return figures;
}

protocol::DeviceFigures FrameService::DeviceFiguresOf(
    const contract::metric::FrameStatistics& stage,
    base::quantity::DeviceIndex index, contract::metric::PhaseTime tail) const {
  protocol::DeviceFigures device{
      .name = node_->devices.at(index.Position()).name,
      .fit = contract::metric::CommitFit::kFits,
      .commit = {},
      .products = {},
      .waiting = {},
  };
  if (index.Position() < committed_.size()) {
    const protocol::DeviceCommit& committed = committed_.at(index.Position());
    device.fit = committed.fit == protocol::DeviceFit::kFits
                     ? contract::metric::CommitFit::kFits
                     : contract::metric::CommitFit::kSatOut;
    device.commit.held_bytes = committed.held_bytes;
    device.commit.held_by_kind = committed.held_by_kind;
  }
  const auto commit =
      std::ranges::find(stage.commit.by_device, device.name,
                        &contract::metric::DeviceCommitStatistics::name);
  if (commit != stage.commit.by_device.end()) {
    device.fit = commit->fit;
    device.commit = commit->figures;
  }
  if (device.fit == contract::metric::CommitFit::kSatOut) {
    return device;
  }
  for (const contract::metric::ProductStatistics& product : stage.products) {
    const auto rendered =
        std::ranges::find(product.render.devices, device.name,
                          &contract::metric::DeviceRenderStatistics::name);
    const protocol::DeviceProductFigures& figures =
        device.products.emplace_back(rendered != product.render.devices.end()
                                         ? ProductFiguresOf(*rendered)
                                         : protocol::DeviceProductFigures());
    device.waiting += figures.waiting;
  }
  device.waiting += tail;
  return device;
}

void FrameService::PostFigures(protocol::RenderNodeFigures figures) {
  UMBRA_LOG_DEBUG(kCluster, "figures: frame {} sent", figures.frame);
  outbox_->Post(
      [figures = std::move(figures)](transport::Connection& connection) {
        return protocol::Send(connection, figures);
      });
}

std::expected<void, base::core::Error> FrameService::Render(
    const protocol::FrameAnnouncement& announced) {
  const base::quantity::FrameIndex number = announced.frame;
  span_ = std::move(next_span_);
  next_span_.reset();
  feeds_->Begin(number, base::quantity::ProductCount(static_cast<std::uint32_t>(
                            announced.products.size())));
  const auto committed = stage_->CommitFrame();
  if (!committed.has_value()) {
    return std::unexpected(committed.error());
  }
  committed_ = *committed;
  // The frame committed is still the one synced last. The next frame
  // syncs once the commit is said.
  std::vector<protocol::ProductView> views = stage_->Views();
  const contract::metric::HeldByKind host_copies = stage_->HostCopies();
  const auto fit = static_cast<std::uint32_t>(std::ranges::count(
      *committed, protocol::DeviceFit::kFits, &protocol::DeviceCommit::fit));
  // A commit that cannot be said is the connection's failure. The calling
  // thread sees it and ends the run, and the frame goes on until then. The
  // post owns the message, since the outbox's thread sends it later,
  // possibly once this frame is gone.
  outbox_->Post([message = protocol::CommittedFrame{
                     .frame = number,
                     .devices = *committed,
                     .views = std::move(views),
                     .host_copies = host_copies,
                 }](transport::Connection& connection) {
    return protocol::Send(connection, message);
  });
  feeds_->Committed(fit);
  next_ = std::unexpected(base::core::Error(base::core::ErrorCode::kInternal,
                                            "no frame synced ahead"));
  if (announced.next.has_value()) {
    next_ = Sync(*announced.next);
  }
  return stage_->FinishFrame();
}

void FrameService::Leave(const std::string& reason) {
  UMBRA_LOG_WARNING(kCluster, "Leaving the run: {}", reason);
  SetState(FrameState::kFailed);
  PostLeave({
      .cause = protocol::LeaveCause::kProblem,
      .reason = reason,
      .message = {},
      .figures = {},
  });
}

void FrameService::LeaveFailed(const std::string& reason,
                               const std::string& message) {
  {
    const std::scoped_lock lock(mutex_);
    if (ended_ == Ended::kYes) {
      UMBRA_LOG_DEBUG(kCluster, "after the run's end: {}: {}", reason, message);
      return;
    }
  }
  UMBRA_LOG_WARNING(kCluster, "Leaving the run: {}: {}", reason, message);
  SetState(FrameState::kFailed);
  PostLeave({
      .cause = protocol::LeaveCause::kProblem,
      .reason = reason,
      .message = message,
      .figures = {},
  });
}

bool FrameService::IsLeaving() const {
  const std::scoped_lock lock(mutex_);
  return leaving_.has_value() && ended_ == Ended::kNo;
}

void FrameService::SayLeaving(
    std::optional<protocol::RenderNodeFigures> figures) {
  std::string reason;
  {
    const std::scoped_lock lock(mutex_);
    if (!leaving_.has_value() || ended_ == Ended::kYes) {
      return;
    }
    reason = *leaving_;
  }
  SetState(FrameState::kLeft);
  PostLeave({
      .cause = protocol::LeaveCause::kAsked,
      .reason = std::move(reason),
      .message = {},
      .figures = std::move(figures),
  });
}

void FrameService::PostLeave(protocol::NodeBye bye) {
  outbox_->Post([bye = std::move(bye)](transport::Connection& connection) {
    return protocol::Send(connection, bye);
  });
}

void FrameService::Fail(const std::string& message) {
  const std::scoped_lock lock(mutex_);
  if (ended_ == Ended::kYes) {
    UMBRA_LOG_DEBUG(kCluster, "after the run's end: {}", message);
    return;
  }
  UMBRA_LOG_WARNING(kCluster, "{}", message);
  state_ = FrameState::kFailed;
}

RunEnd FrameService::End(RunEnd how) {
  feeds_->Stop();
  {
    const std::scoped_lock lock(mutex_);
    ended_ = Ended::kYes;
  }
  changed_.notify_all();
  rendering_.reset();
  if (how == RunEnd::kRunEnded) {
    AwaitCoordinatorNodeClose(*connection_);
  }
  return how;
}

FrameState FrameService::State() const {
  const std::scoped_lock lock(mutex_);
  return state_;
}

void FrameService::SetState(FrameState state) {
  const std::scoped_lock lock(mutex_);
  state_ = state;
}

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
