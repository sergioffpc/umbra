// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node serves a run's frames, and sends its heartbeat.
// src/remote/frame_service.h says what the service is. Within the render
// node's run, it takes steps 2, 3, 7 and 8 of src/remote/render_node.cc.
//
// The service runs on two threads:
// 1. The calling thread receives one message at a time, within kPoll, and
//    acts on it at once. A block or a grant goes to the feeds. A frame
//    announced goes to the frame's thread, under the service's lock.
// 2. The frame's thread goes through the frames announced. It says how
//    they have gone through the service's state. The calling thread reads
//    that state after each receive, and ends the run once the frames are
//    done.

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
#include "outbox.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/core/file_system.h"
#include "umbra/core/live_devices.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/core/thread_setup.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/peak_rss.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::cluster::ReceiveStatus;

// The products of `paths`, as a log line names them.
std::string ListOf(std::span<const std::string> paths) {
  std::string list;
  for (const std::string& path : paths) {
    list += list.empty() ? path : ", " + path;
  }
  return list.empty() ? "none" : list;
}

// A device's render of a product, `rendered`, as kFigures carries it.
DeviceProductFigures ProductFiguresOf(
    const render::DeviceRenderStatistics& rendered) {
  return {
      .passes = rendered.passes,
      .batches = rendered.batches,
      .batch_time = rendered.batch_time,
      .time = rendered.time,
      .waiting = rendered.waiting,
      .dropped_samples = rendered.dropped_samples,
  };
}

// Puts the live figures of `node`'s devices on the process's board, as
// render node 0.
void PostOwnDevices(const RenderNode& node,
                    std::span<const core::LiveFigures> figures) {
  core::PostLiveDevices(0, node.host, NamedFiguresOf(node.devices, figures),
                        std::chrono::steady_clock::now());
}

}  // namespace

void Beat(const std::stop_token& stop, Outbox& outbox,
          const BeatSources& sources, const Clock& clock) {
  core::ConfigureThread("heartbeat");
  // An interruptible sleep. It wakes every kPoll to read the clock, which
  // may be a test's own, or at once when `stop` is requested.
  std::mutex sleeping;
  std::condition_variable_any wake;
  std::unique_lock lock(sleeping);
  auto next = clock() + kHeartbeatInterval;
  while (!wake.wait_for(lock, stop, kPoll, [] { return false; }) &&
         !stop.stop_requested()) {
    if (clock() < next) {
      continue;
    }
    NodeHeartbeat heartbeat = sources.feeds->Heartbeat();
    heartbeat.devices = sources.stage->LiveFigures();
    PostOwnDevices(*sources.node, heartbeat.devices);
    outbox.Post(
        [heartbeat = std::move(heartbeat)](cluster::Connection& connection) {
          return Send(connection, heartbeat);
        });
    next = clock() + kHeartbeatInterval;
  }
  // The run's devices render no more.
  core::ForgetLiveDevices(0);
}

RunEnd FrameService::Run() {
  rendering_.emplace([this] {
    core::ConfigureThread("frame");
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
    StartLeaving("it was asked to stop");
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
  if (!left.has_value() && IsSilent(received->status)) {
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

bool FrameService::IsSilent(ReceiveStatus status) {
  if (status == ReceiveStatus::kMessage) {
    silence_.Heard();
    return false;
  }
  if (!silence_.IsLong()) {
    return false;
  }
  UMBRA_LOG_WARNING(kCluster,
                    "Lost the coordinator node: it was silent for {} s",
                    kSilence.count());
  connection_->Close();
  return true;
}

std::optional<RunEnd> FrameService::AwaitClose(RunEnd left) {
  const auto now = std::chrono::steady_clock::now();
  if (!left_at_.has_value()) {
    left_at_ = now;
  } else if (now - *left_at_ > kSilence) {
    connection_->Close();
    return left;
  }
  return std::nullopt;
}

void FrameService::AwaitCoordinatorNodeClose() {
  const auto until = std::chrono::steady_clock::now() + kSilence;
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection_->Receive(kPoll);
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      return;
    }
  }
  connection_->Close();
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
    case MessageKind::kBlock:
      if (const auto block = ReadBlock(payload); block.has_value()) {
        feeds_->Give(*block);
      }
      return std::nullopt;
    case MessageKind::kFilmSend:
      if (const auto grant = ReadFilmGrant(payload); grant.has_value()) {
        feeds_->Grant(grant->product);
      }
      return std::nullopt;
    case MessageKind::kFrame:
      return Announced(payload);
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
                      cluster::MessageKindName(kind));
      return std::nullopt;
  }
}

std::optional<RunEnd> FrameService::Announced(
    std::span<const std::byte> payload) {
  auto frame = ReadFrame(payload);
  if (!frame.has_value() || frame->frame >= run_->time_codes.size()) {
    UMBRA_LOG_WARNING(kCluster, "A malformed frame from the coordinator node");
    connection_->Close();
    return RunEnd::kFailed;
  }
  feeds_->Announced(frame->frame);
  {
    const std::scoped_lock lock(mutex_);
    announced_.push_back(*std::move(frame));
  }
  changed_.notify_all();
  return std::nullopt;
}

std::optional<FrameAnnouncement> FrameService::NextAnnounced() {
  const std::scoped_lock lock(mutex_);
  while (announced_.empty() && ended_ == Ended::kNo && !leaving_.has_value()) {
    changed_.wait(mutex_);
  }
  if (announced_.empty() || leaving_.has_value()) {
    return std::nullopt;
  }
  FrameAnnouncement next = std::move(announced_.front());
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
  std::expected<std::vector<std::string>, core::Error> synced =
      Sync(announced->frame);
  while (true) {
    if (!IsRenderable(*announced, synced)) {
      return;
    }
    const std::uint32_t number = announced->frame;
    if (auto rendered = Render(number, synced->size()); !rendered.has_value()) {
      LeaveFailed(std::format("it failed to render frame {}", number),
                  std::string(rendered.error().message()));
      return;
    }
    announced = AwaitNextReporting(number);
    if (!announced.has_value()) {
      return;
    }
    if (announced->frame != number + 1) {
      Fail(std::format("Frame {} announced after frame {}", announced->frame,
                       number));
      return;
    }
    synced = std::move(next_);
  }
}

std::optional<FrameAnnouncement> FrameService::AwaitNextReporting(
    std::uint32_t number) {
  const auto finished = std::chrono::steady_clock::now();
  std::optional<FrameAnnouncement> announced = NextAnnounced();
  RenderNodeFigures figures =
      FiguresOf(number, std::chrono::steady_clock::now() - finished);
  if (announced.has_value() || !IsLeaving()) {
    PostFigures(std::move(figures));
  } else {
    SayLeaving(std::move(figures));
  }
  return announced;
}

bool FrameService::IsRenderable(
    const FrameAnnouncement& announced,
    const std::expected<std::vector<std::string>, core::Error>& synced) {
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

std::expected<std::vector<std::string>, core::Error> FrameService::Sync(
    std::uint32_t number) {
  feeds_->Prepare(number);
  next_span_.emplace();
  return stage_->SyncFrame(number, run_->time_codes.at(number));
}

RenderNodeFigures FrameService::FiguresOf(
    std::uint32_t number, std::chrono::steady_clock::duration tail) {
  const render::FrameStatistics stage = stage_->FrameFigures();
  RenderNodeFigures figures;
  figures.frame = number;
  if (load_ == Load::kToSend) {
    figures.load = stage_->LoadFigures();
    load_ = Load::kSent;
  }
  figures.sync = stage.sync;
  figures.commit = stage.commit.time;
  for (std::size_t index = 0; index < node_->devices.size(); ++index) {
    figures.devices.push_back(
        DeviceFiguresOf(stage, index, render::PhaseTime(tail)));
  }
  figures.film_wait = feeds_->film_wait();
  if (const auto link = connection_->link(); link.has_value()) {
    figures.send_buffer_ceiling = link->send_buffer_ceiling;
  }
  if (span_.has_value()) {
    figures.time = std::chrono::steady_clock::now() - span_->start;
    figures.system = span_->meter.Read();
  }
  figures.peak_rss_bytes = render::PeakRssBytes();
  figures.scene_file_system = core::FileSystemOf(run_->scene);
  return figures;
}

DeviceFigures FrameService::DeviceFiguresOf(
    const render::FrameStatistics& stage, std::size_t index,
    render::PhaseTime tail) const {
  DeviceFigures device{
      .name = node_->devices.at(index).name,
      .fit = render::CommitFit::kFits,
      .commit = {},
      .products = {},
      .waiting = {},
  };
  if (index < committed_.size()) {
    device.fit = committed_.at(index).fit == DeviceFit::kFits
                     ? render::CommitFit::kFits
                     : render::CommitFit::kSatOut;
    device.commit.held_bytes = committed_.at(index).held_bytes;
  }
  const auto commit = std::ranges::find(stage.commit.by_device, device.name,
                                        &render::DeviceCommitStatistics::name);
  if (commit != stage.commit.by_device.end()) {
    device.fit = commit->fit;
    device.commit = commit->figures;
  }
  if (device.fit == render::CommitFit::kSatOut) {
    return device;
  }
  for (const render::ProductStatistics& product : stage.products) {
    const auto rendered =
        std::ranges::find(product.render.devices, device.name,
                          &render::DeviceRenderStatistics::name);
    const DeviceProductFigures& figures = device.products.emplace_back(
        rendered != product.render.devices.end() ? ProductFiguresOf(*rendered)
                                                 : DeviceProductFigures());
    device.waiting += figures.waiting;
  }
  device.waiting += tail;
  return device;
}

void FrameService::PostFigures(RenderNodeFigures figures) {
  UMBRA_LOG_DEBUG(kCluster, "figures: frame {} sent", figures.frame);
  outbox_->Post(
      [figures = std::move(figures)](cluster::Connection& connection) {
        return Send(connection, figures);
      });
}

std::expected<void, core::Error> FrameService::Render(std::uint32_t number,
                                                      std::size_t products) {
  span_ = std::move(next_span_);
  next_span_.reset();
  feeds_->Begin(number, products);
  const auto committed = stage_->CommitFrame();
  if (!committed.has_value()) {
    return std::unexpected(committed.error());
  }
  committed_ = *committed;
  // The frame committed is still the one synced last. The next frame
  // syncs once the commit is said.
  std::vector<ProductView> views = stage_->Views();
  const auto fit = static_cast<std::uint32_t>(
      std::ranges::count(*committed, DeviceFit::kFits, &DeviceCommit::fit));
  // A commit that cannot be said is the connection's failure. The calling
  // thread sees it and ends the run, and the frame goes on until then. The
  // post owns the message, since the outbox's thread sends it later,
  // possibly once this frame is gone.
  outbox_->Post([message = CommittedFrame{
                     .frame = number,
                     .devices = *committed,
                     .views = std::move(views),
                 }](cluster::Connection& connection) {
    return Send(connection, message);
  });
  feeds_->Committed(fit);
  next_ = std::unexpected(
      core::Error(core::ErrorCode::kInternal, "no frame synced ahead"));
  if (number + 1 < run_->time_codes.size()) {
    next_ = Sync(number + 1);
  }
  return stage_->FinishFrame();
}

void FrameService::Leave(const std::string& reason) {
  UMBRA_LOG_WARNING(kCluster, "Leaving the run: {}", reason);
  SetState(FrameState::kFailed);
  PostLeave({.reason = reason, .message = {}, .figures = {}});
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
  PostLeave({.reason = reason, .message = message, .figures = {}});
}

bool FrameService::IsLeaving() const {
  const std::scoped_lock lock(mutex_);
  return leaving_.has_value() && ended_ == Ended::kNo;
}

void FrameService::SayLeaving(std::optional<RenderNodeFigures> figures) {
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
      .reason = std::move(reason),
      .message = {},
      .figures = std::move(figures),
  });
}

void FrameService::PostLeave(NodeLeave leave) {
  outbox_->Post([leave = std::move(leave)](cluster::Connection& connection) {
    return Send(connection, leave);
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
    AwaitCoordinatorNodeClose();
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

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END
