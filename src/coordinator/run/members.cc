// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node holds the render nodes of a run. See members.h for
// the threads and why each exists.
//
// 1. The listener's thread accepts the connections, and hands each one over.
// 2. Each round of Next first sends the run to the connections handed over.
//    They join from then on.
// 3. Next then looks at each connection in turn, from the one after the
//    last that had a message:
//    a. An accepted render node's message, or its lost connection, is for
//       the run to deal with.
//    b. A joining render node's join is checked against the coordinator node's
//       stage identity, and accepted or refused.
//    c. A joining render node's heartbeat is heard. It beats while it opens
//       its stage, and stays out of the run. A heartbeat that does not read
//       turns it away.
//    d. A joining render node's leave, or any other message of it, turns
//       it away.
//    e. A joining render node that is lost is forgotten. It is lost when its
//       connection closes, or when it is silent too long, as in step 5.
//    Every heartbeat's sampled waits, a joining or an accepted render
//    node's, go on the process's board of waits for the IO line. A render
//    node that leaves the members leaves that board too.
// 4. When no connection has anything, Next rests kIdle, and then gives no
//    event. It polls each connection in turn with a Receive that waits for
//    nothing. A network::transport::Connection can wait only on itself. A wait
//    on every connection at once would need a set of connections in the cluster
//    module. That set would rest on poll(2) over TCP, and on a shared
//    condition in memory. At kIdle, the rest delays a render node's request
//    by at most a millisecond. The render node's block lasts T. An idle
//    coordinator node wakes once a millisecond.
// 5. In the round, a render node is lost when two things hold. Its
//    connection has nothing waiting, and it was last heard from more than
//    kSilence ago. A render node beats from the run on, while it opens its
//    stage too (docs/adr/0077-a-hello-names-the-render-nodes-host.md). So
//    its silence counts from the moment it is sent the run, joining or
//    accepted.
// 6. The heartbeat thread reads the clock every kBeatPoll. Once
//    kHeartbeatInterval has passed since the last heartbeat, it sends one
//    to each render node in the run. Those render nodes are the accepted
//    ones, kept apart in in_run_ under a lock of their own. The heartbeat
//    thread thus never reads the round's state, which belongs to the
//    coordinator node's thread alone.
// 7. Every message to a render node goes through Sent, on either thread.
//    Sent holds wire_mutex_ for the whole send, so the two threads take
//    turns. Sent also marks the send under way for the watchdog thread.
//    Every kWatch, the watchdog looks at how many bytes the connection has
//    written (ProgressWatch, liveness.h). It closes the connection once the
//    count has not moved for kSilence.
// 8. A render node goes from joining to accepted in Join, and from accepted
//    to gone in Remove. It never goes back. Each move asserts the state it
//    leaves. Next likewise asserts that Begin gave it the run.
//
//   joining ──Join──► accepted ──Remove──► gone

#include "members.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/plural.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/machine/live_waits.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::network::transport::MessageKind;
using ::umbra::network::transport::ReceiveStatus;

// How long the listener waits for a connection before it checks again
// whether to stop.
constexpr std::chrono::milliseconds kAcceptWait{250};
// How long the listener rests when a wait ended at once without a
// connection, as an in-memory listener's wait does.
constexpr std::chrono::milliseconds kAcceptPause{5};
// How long Next rests when no connection has anything. The rest is short
// beside the round trip of a block request. A render node sends that
// request before it runs out of passes.
constexpr std::chrono::milliseconds kIdle{1};
// How often the watchdog looks at the send under way.
constexpr std::chrono::milliseconds kWatch{100};
// How often the heartbeat thread reads the clock, a test's clock included,
// to see whether a heartbeat is due. A heartbeat goes out at most this late.
constexpr std::chrono::milliseconds kBeatPoll{100};

// Sleeps for `duration`, or less once `stop` is requested. A thread of
// Members sleeps so between two looks. Gives whether to look again, which
// is false once stopped.
bool ShouldLookAgain(const std::stop_token& stop,
                     std::chrono::milliseconds duration) {
  std::mutex sleeping;
  std::condition_variable_any wake;
  std::unique_lock asleep(sleeping);
  static_cast<void>(
      wake.wait_for(asleep, stop, duration, [] { return false; }));
  return !stop.stop_requested();
}

// `member`, which has joined, as the debug line of its join names it. The
// text gives its name, address and devices.
std::string JoinOf(const Member& member) {
  const std::size_t devices = member.figures.devices.size();
  return std::format("{}, {}, {} {}", member.Name(),
                     network::transport::FormatEndpoint(member.link.peer),
                     devices,
                     base::diagnostic::Plural(devices, "device", "devices"));
}

// Puts the sampled waits that `member`'s `heartbeat` carries on the
// process's board, for the IO line
// (include/umbra/base/machine/live_waits.h).
void PostWaits(const Member& member,
               const network::protocol::NodeHeartbeat& heartbeat) {
  base::machine::PostLiveWaits(member.figures.number, member.figures.host,
                               {
                                   .disk = heartbeat.sampled_disk,
                                   .network = heartbeat.sampled_network,
                               },
                               std::chrono::steady_clock::now());
}

// Puts the sampled waits on the process's board when `received` is a
// heartbeat of the accepted `member` that reads. The run reads the rest of
// the heartbeat, and faults one that does not read.
void PostHeartbeatWaits(const Member& member,
                        const network::transport::Received& received) {
  if (received.kind != MessageKind::kHeartbeat) {
    return;
  }
  if (const auto heartbeat = network::protocol::ReadHeartbeat(received.payload);
      heartbeat.has_value()) {
    PostWaits(member, *heartbeat);
  }
}

}  // namespace

std::string Member::Name() const {
  return figures.host.IsEmpty()
             ? std::format("render node {} (joining)", figures.number)
             : std::format("render node {} ({})", figures.number, figures.host);
}

Members::Members(network::transport::Listener& listener,
                 const network::protocol::Clock& clock)
    : listener_(&listener),
      clock_(&clock),
      accepting_([this](const std::stop_token& stop) { Accept(stop); }),
      watching_([this](const std::stop_token& stop) { Watch(stop); }),
      beating_([this](const std::stop_token& stop) { Beat(stop); }) {}

Members::~Members() {
  // Stop the heartbeat thread first. The watchdog still runs, and ends a
  // heartbeat send that makes no progress.
  beating_.request_stop();
  if (beating_.joinable()) {
    beating_.join();
  }
  watching_.request_stop();
  if (watching_.joinable()) {
    watching_.join();
  }
  accepting_.request_stop();
  if (accepting_.joinable()) {
    accepting_.join();
  }
  for (const std::unique_ptr<Member>& member : members_) {
    member->link.control->Close();
    base::machine::ForgetLiveWaits(member->figures.number);
  }
}

void Members::Accept(const std::stop_token& stop) {
  base::thread::ConfigureThread("accept");
  while (!stop.stop_requested()) {
    auto accepted = listener_->Accept(kAcceptWait);
    if (!accepted.has_value()) {
      const std::scoped_lock lock(mutex_);
      failed_ = accepted.error();
      return;
    }
    if (!accepted->has_value()) {
      std::this_thread::sleep_for(kAcceptPause);
      continue;
    }
    const std::scoped_lock lock(mutex_);
    connected_.push_back(std::move(**accepted));
  }
}

std::expected<MemberEvent, base::core::Error> Members::Next() {
  UMBRA_ASSERT(begun_ == Begun::kYes,
               "the coordinator node begins the run among its render nodes "
               "before its first round, which sends them the run");
  std::deque<network::transport::Link> connected;
  {
    const std::scoped_lock lock(mutex_);
    if (failed_.has_value()) {
      return std::unexpected(*failed_);
    }
    connected.swap(connected_);
  }
  for (network::transport::Link& link : connected) {
    Admit(std::move(link));
  }
  for (std::size_t tried = 0; tried < members_.size(); ++tried) {
    const std::size_t position = (next_ + tried) % members_.size();
    if (auto event = Look(position)) {
      next_ = position + 1;
      return *std::move(event);
    }
  }
  std::this_thread::sleep_for(kIdle);
  return MemberEvent{};
}

std::optional<MemberEvent> Members::Look(std::size_t position) {
  Member& member = *members_.at(position);
  if (member.state == Member::State::kGone) {
    return std::nullopt;
  }
  const auto received =
      member.link.control->Receive(std::chrono::milliseconds(0));
  if (received.has_value() && received->status == ReceiveStatus::kTimedOut) {
    // Silence is judged only once nothing is waiting. See liveness.h.
    if ((*clock_)() - member.heard <= network::protocol::kSilence) {
      return std::nullopt;
    }
    return Silent(position);
  }
  if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
    return Lost(position);
  }
  member.heard = (*clock_)();
  return Received(position, *received);
}

MemberEvent Members::Lost(std::size_t position) {
  Member& member = *members_.at(position);
  if (member.state == Member::State::kAccepted) {
    const std::scoped_lock lock(member.closed_mutex);
    return {
        .kind = MemberEvent::Kind::kLost,
        .member = &member,
        .received = {},
        .reason = member.closed.empty() ? std::string("its connection closed")
                                        : member.closed,
    };
  }
  ForgetJoining(position, "its connection closed");
  return {};
}

MemberEvent Members::Silent(std::size_t position) {
  Member& member = *members_.at(position);
  std::string reason = std::format("it sent nothing for {} s",
                                   network::protocol::kSilence.count());
  if (member.state == Member::State::kAccepted) {
    return {
        .kind = MemberEvent::Kind::kLost,
        .member = &member,
        .received = {},
        .reason = std::move(reason),
    };
  }
  ForgetJoining(position, reason);
  return {};
}

void Members::ForgetJoining(std::size_t position, std::string_view why) {
  const Member& member = *members_.at(position);
  UMBRA_LOG_WARNING(kCluster, "Lost {} before it joined: {}", member.Name(),
                    why);
  member.link.control->Close();
  base::machine::ForgetLiveWaits(member.figures.number);
  members_.erase(members_.begin() + static_cast<std::ptrdiff_t>(position));
  lost_joining_ = LostJoining::kYes;
}

MemberEvent Members::Received(std::size_t position,
                              const network::transport::Received& received) {
  Member& member = *members_.at(position);
  if (member.state == Member::State::kAccepted) {
    PostHeartbeatWaits(member, received);
    return {
        .kind = MemberEvent::Kind::kMessage,
        .member = &member,
        .received = received,
        .reason = {},
    };
  }
  return Joining(position, received);
}

void Members::Admit(network::transport::Link link) {
  auto member = std::make_unique<Member>();
  member->link = std::move(link);
  member->figures.number = member->link.render_node;
  member->figures.host = member->link.host;
  if (auto sent = network::protocol::Send(*member->link.control, run_);
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "join: {}, the run not sent: {}", member->Name(),
                    sent.error().message());
    return;
  }
  UMBRA_LOG_DEBUG(kCluster, "join: {} connected from {}, sent the run",
                  member->Name(),
                  network::transport::FormatEndpoint(member->link.peer));
  // The render node beats from the run on, so its silence counts from now.
  member->heard = (*clock_)();
  members_.push_back(std::move(member));
}

MemberEvent Members::Joining(std::size_t position,
                             const network::transport::Received& received) {
  const Member& member = *members_.at(position);
  if (received.kind == MessageKind::kBye) {
    const auto left = network::protocol::ReadBye(received.payload);
    std::string reason = left.has_value() ? left->reason : "no reason";
    UMBRA_LOG_WARNING(kCluster, "{} cannot take part in the run: {}",
                      member.Name(), reason);
    TurnAway(position, std::move(reason));
    return {};
  }
  if (received.kind == MessageKind::kHeartbeat) {
    // A render node beats while it opens its stage, and stays out of the run.
    return HearJoining(position, received);
  }
  if (received.kind != MessageKind::kReady) {
    std::string reason =
        std::format("a {} message instead of joining",
                    network::transport::MessageKindName(received.kind));
    UMBRA_LOG_WARNING(kCluster, "Turned {} away: {}", member.Name(), reason);
    TurnAway(position, std::move(reason));
    return {};
  }
  auto ready = network::protocol::ReadReady(received.payload);
  if (!ready.has_value()) {
    UMBRA_LOG_WARNING(kCluster, "Turned {} away: {}", member.Name(),
                      ready.error().message());
    TurnAway(position, std::string(ready.error().message()));
    return {};
  }
  return Join(position, *std::move(ready));
}

MemberEvent Members::HearJoining(
    std::size_t position, const network::transport::Received& heartbeat) {
  const Member& member = *members_.at(position);
  const auto heard = network::protocol::ReadHeartbeat(heartbeat.payload);
  if (!heard.has_value()) {
    UMBRA_LOG_WARNING(kCluster, "Turned {} away: {}", member.Name(),
                      heard.error().message());
    TurnAway(position, std::string(heard.error().message()));
    return {};
  }
  PostWaits(member, *heard);
  return {};
}

MemberEvent Members::Join(std::size_t position,
                          network::protocol::NodeReady ready) {
  Member& member = *members_.at(position);
  UMBRA_ASSERT(member.state == Member::State::kJoining,
               "Received hands Joining only the messages of a render node "
               "not accepted yet, and Look skips one gone");
  member.figures.devices = std::move(ready.devices);
  member.figures.load_time = ready.load_time;
  if (auto differs =
          contract::provenance::IdentityDifference(identity_, ready.identity)) {
    Refuse(position, *std::move(differs));
    return {};
  }
  if (auto sent = member.link.control->Send(MessageKind::kAccepted, {});
      !sent.has_value()) {
    UMBRA_LOG_WARNING(kCluster, "Lost {} as it joined: {}", member.Name(),
                      sent.error().message());
    base::machine::ForgetLiveWaits(member.figures.number);
    members_.erase(members_.begin() + static_cast<std::ptrdiff_t>(position));
    return {};
  }
  const std::size_t devices = member.figures.devices.size();
  UMBRA_LOG_DEBUG(kCluster, "join: {}, accepted", JoinOf(member));
  UMBRA_LOG_INFO(kCluster, "Render node {} ({}) joined, with {} {}",
                 member.figures.number, member.figures.host, devices,
                 base::diagnostic::Plural(devices, "device", "devices"));
  member.state = Member::State::kAccepted;
  accepted_.push_back(&member);
  {
    const std::scoped_lock lock(in_run_mutex_);
    in_run_.push_back(&member);
  }
  return {
      .kind = MemberEvent::Kind::kJoined,
      .member = &member,
      .received = {},
      .reason = {},
  };
}

void Members::Refuse(std::size_t position, std::string reason) {
  const Member& member = *members_.at(position);
  UMBRA_LOG_DEBUG(kCluster, "join: {}, refused: {}", JoinOf(member), reason);
  UMBRA_LOG_WARNING(kCluster, "Refused {}: {}", member.Name(), reason);
  if (auto sent = network::protocol::Send(
          *member.link.control, network::protocol::Refusal{.reason = reason});
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "the refusal not sent: {}",
                    sent.error().message());
  }
  TurnAway(position, std::move(reason));
}

void Members::TurnAway(std::size_t position, std::string reason) {
  Member& member = *members_.at(position);
  turned_away_.push_back({
      .number = member.figures.number,
      .host = member.figures.host,
      .reason = std::move(reason),
  });
  member.link.control->Close();
  base::machine::ForgetLiveWaits(member.figures.number);
  members_.erase(members_.begin() + static_cast<std::ptrdiff_t>(position));
}

Member* UMBRA_NULLABLE
Members::Find(base::identity::RenderNodeId number) const {
  for (Member* const member : accepted_) {
    if (member->IsLive() && member->figures.number == number) {
      return member;
    }
  }
  return nullptr;
}

bool Members::HasLive() const {
  return std::ranges::any_of(
      accepted_, [](const Member* member) { return member->IsLive(); });
}

bool Members::HasJoining() {
  {
    const std::scoped_lock lock(mutex_);
    if (!connected_.empty()) {
      return true;
    }
  }
  return std::ranges::any_of(members_,
                             [](const std::unique_ptr<Member>& member) {
                               return member->state == Member::State::kJoining;
                             });
}

void Members::Remove(Member& member) {
  UMBRA_ASSERT(member.state == Member::State::kAccepted,
               "only a render node in the run leaves it: Next gives events "
               "of accepted render nodes alone, and looks at none gone");
  {
    const std::scoped_lock lock(in_run_mutex_);
    std::erase(in_run_, &member);
  }
  member.state = Member::State::kGone;
  member.link.control->Close();
  base::machine::ForgetLiveDevices(member.figures.number);
  base::machine::ForgetLiveWaits(member.figures.number);
}

void Members::Beat(const std::stop_token& stop) {
  base::thread::ConfigureThread("heartbeat");
  auto next = (*clock_)() + network::protocol::kHeartbeatInterval;
  while (ShouldLookAgain(stop, kBeatPoll)) {
    if ((*clock_)() < next) {
      continue;
    }
    std::vector<Member*> in_run;
    {
      const std::scoped_lock lock(in_run_mutex_);
      in_run = in_run_;
    }
    for (Member* const member : in_run) {
      SendEmpty(*member, MessageKind::kHeartbeat);
    }
    next = (*clock_)() + network::protocol::kHeartbeatInterval;
  }
}

void Members::SendEmpty(Member& member, MessageKind kind) {
  Sent(member, [kind](network::transport::Connection& connection) {
    return connection.Send(kind, {});
  });
}

void Members::Sent(Member& member,
                   const std::function<std::expected<void, base::core::Error>(
                       network::transport::Connection&)>& send) {
  network::transport::Connection& connection = *member.link.control;
  const std::scoped_lock turn(wire_mutex_);
  {
    const std::scoped_lock lock(send_mutex_);
    sending_ = &connection;
    ++sends_;
    stalled_ = Stalled::kNo;
  }
  const auto sent = send(connection);
  Stalled stalled = Stalled::kNo;
  {
    const std::scoped_lock lock(send_mutex_);
    sending_ = nullptr;
    stalled = stalled_;
  }
  if (sent.has_value()) {
    return;
  }
  UMBRA_LOG_DEBUG(kCluster, "a message to {} not sent: {}", member.Name(),
                  sent.error().message());
  const std::scoped_lock lock(member.closed_mutex);
  if (member.closed.empty()) {
    member.closed =
        stalled == Stalled::kYes
            ? std::format("a send to it made no progress for {} s",
                          network::protocol::kSilence.count())
            : std::format("a send to it failed: {}", sent.error().message());
  }
  connection.Close();
}

void Members::Watch(const std::stop_token& stop) {
  base::thread::ConfigureThread("send watch");
  network::protocol::ProgressWatch progress(*clock_);
  std::uint64_t watched = 0;
  while (ShouldLookAgain(stop, kWatch)) {
    const std::scoped_lock lock(send_mutex_);
    if (sending_ == nullptr) {
      progress.Look(network::protocol::Backlog::kEmpty, {});
      continue;
    }
    // A new send since the last look. Its time runs from now.
    if (sends_ != watched) {
      watched = sends_;
      progress.Look(network::protocol::Backlog::kEmpty, {});
    }
    progress.Look(network::protocol::Backlog::kPending,
                  sending_->figures().sent_bytes);
    if (progress.IsLong() && stalled_ == Stalled::kNo) {
      stalled_ = Stalled::kYes;
      sending_->Close();
    }
  }
}

void Members::End() {
  for (Member* const member : accepted_) {
    if (member->IsLive()) {
      SendEmpty(*member, MessageKind::kEnd);
    }
  }
}

void Members::Close() {
  {
    const std::scoped_lock lock(in_run_mutex_);
    in_run_.clear();
  }
  for (const std::unique_ptr<Member>& member : members_) {
    member->link.control->Close();
  }
}

}  // namespace umbra::coordinator::run
