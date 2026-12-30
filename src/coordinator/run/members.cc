// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node looks after the render nodes of a run.
// src/coordinator/run/members.h says which threads there are, and why.
//
// 1. Accepting. The accept thread greets each render node that connects, and
//    hands its connection over. When the listener fails, the thread warns of
//    it once, and ends. The render nodes that are connected stay in the run,
//    and no other joins it.
// 2. A round. Next first admits the connections handed over: each gets an
//    outbox, which sends it the run. It lets go of the refused render nodes
//    whose refusal has gone. Then it looks at the connections, from the one
//    after the last that gave an event:
//    a. A message of an accepted render node, or its loss, goes to the run.
//    b. The join of a joining render node is checked against the coordinator
//       node's stage identity, and accepted or refused.
//    c. A heartbeat of a joining render node says that it is alive. One that
//       does not decode turns it away, and so does any other message. Once
//       a heartbeat says that the render node's GPUs have compiled their
//       programs for kCompileShown, the compile shows as a line of its own,
//       which kReady ends. A leave that it was asked for is no refusal: the
//       render node is forgotten. So is one whose devices are not of the run's
//       kind.
//    d. A joining render node that is lost is forgotten.
//    Every heartbeat carries the time that the render node waited on files. It
//    goes on the process's board, for the IO line of the progress, until the
//    render node is gone.
// 3. The rest. A connection can wait only for a message of its own, and not for
//    one of any connection. So Next asks each of them without waiting, and
//    sleeps kIdle, 1 ms, when none has anything. That delays an answer by about
//    1 ms, which is little beside a zone's T of 1 s or more.
// 4. Silence. Each render node has a SilenceWatch
//    (include/umbra/network/protocol/liveness.h). A render node is lost when
//    its connection has nothing waiting, and its watch has heard nothing for
//    more than kSilence. That counts from the moment when the run is posted to
//    it (docs/adr/0077-a-hello-names-the-render-nodes-host.md).
// 5. Slow stages. The same look warns of a joining render node that is not
//    silent, when a line is due. It does so only when nothing is waiting to be
//    read, since a kReady that waits says that the stage is open.
// 6. Heartbeats. The heartbeat thread reads the clock every kBeatPoll. When a
//    second has passed since the last heartbeat, it posts one to each render
//    node that was sent the run. It finds them in reached_, which has a lock of
//    its own. So it never reads the state of the round.
// 7. Watching the sends. Every kWatch, the send watch looks at each outbox. An
//    outbox closes its connection when nothing of its sends has moved for more
//    than kSilence. The next look at the connection finds it closed.
// 8. States. A render node goes from joining to accepted in Join, and from
//    accepted to gone in Remove, and never back:
//
//   joining ──Join──▶ accepted ──Remove──▶ gone
//      │
//      └── refused, turned away or lost: destroyed

#include "members.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/plural.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/machine/live_waits.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/contract/stage_identity/stage_identity.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/service/outbox.h"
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
// How long Next rests when no connection has anything. A request for a zone
// waits that long at most for the round to start. The render node sends it
// before its devices run out, so they do not notice.
constexpr std::chrono::milliseconds kIdle{1};
// How often the send watch looks at the outboxes.
constexpr std::chrono::milliseconds kWatch{100};
// How often the heartbeat thread reads the clock, a test's clock included,
// to see whether a heartbeat is due. A heartbeat goes out at most this late.
constexpr std::chrono::milliseconds kBeatPoll{100};

// Sleeps for `duration`, or until `stop` is requested. A thread of Members
// sleeps like this between two looks. Returns whether to look again: not once
// stopped.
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

// Puts the time that `member` waited on files, as its `heartbeat` says, on the
// process's board for the IO line of the progress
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

// Does the same for `received`, if it is a heartbeat of the accepted `member`
// that decodes. The run reads the rest of the heartbeat, and loses a render
// node whose heartbeat does not decode.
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

// Warns that `member` is still opening its stage, or compiling its programs,
// when it is joining and a line is due at `now`. Sets when the next line is
// due: the first doubling of kSlowStage that is still to come.
void WarnOfSlowStage(Member& member,
                     std::chrono::steady_clock::time_point now) {
  const auto joining = now - member.joining_since;
  if (member.state != Member::State::kJoining || joining < member.slow_after) {
    return;
  }
  UMBRA_LOG_WARNING(kCluster, "{} is still {} after {}", member.Name(),
                    member.compiling != nullptr ? "compiling its GPU programs"
                                                : "opening the stage",
                    base::diagnostic::FormatDuration(joining));
  while (member.slow_after <= joining) {
    member.slow_after *= 2;
  }
}

// Shows the compile of `member`'s programs as a line of its own, once its
// heartbeat says that it has lasted kCompileShown or more. The line names the
// devices that compile, and counts no work, only its time.
void ShowCompile(
    Member& member,
    const std::optional<network::protocol::NodeCompile>& compiling) {
  if (member.compiling != nullptr || !compiling.has_value() ||
      compiling->time < kCompileShown) {
    return;
  }
  std::string devices;
  for (const std::string& device : compiling->devices) {
    devices += (devices.empty() ? ": " : ", ") + device;
  }
  member.compiling = std::make_unique<base::diagnostic::ProgressPhase>(
      std::format("Compiling the GPU programs of {}{}", member.Name(), devices),
      "");
}

// Ends the line of `member`'s compile, if it shows one, as its kReady comes.
// The line's time is `compile`, as the render node measured it. A compile that
// took the render node no time to note, since a cache held the programs after
// all, ends with the line's own time.
void EndCompile(Member& member,
                std::optional<std::chrono::nanoseconds> compile) {
  if (member.compiling == nullptr) {
    return;
  }
  if (compile.has_value()) {
    static_cast<void>(
        member.compiling->FinishAt(member.compiling->start() + *compile));
  } else {
    static_cast<void>(member.compiling->Finish());
  }
  member.compiling.reset();
}

// Why the render node of `bye` leaves: its reason, then the error if there is
// one.
std::string WhyOf(const network::protocol::NodeBye& bye) {
  return bye.message.empty() ? bye.reason
                             : std::format("{}: {}", bye.reason, bye.message);
}

}  // namespace

std::string Member::Name() const {
  return figures.host.IsEmpty()
             ? std::format("render node {} (joining)", figures.number)
             : std::format("render node {} ({})", figures.number, figures.host);
}

network::service::Outbox& Member::Outbox() {
  UMBRA_ASSERT(outbox.has_value(),
               "the coordinator node gives a render node its outbox as it "
               "admits it, before it sends it anything");
  return *outbox;
}

std::string LogLeave(const Member& member,
                     const network::protocol::NodeBye& bye) {
  std::string why = WhyOf(bye);
  switch (bye.cause) {
    case network::protocol::LeaveCause::kAsked:
      UMBRA_LOG_INFO(kCluster, "{} left the run: {}", member.Name(), why);
      break;
    // An accepted render node is of the run's kind. One that says otherwise has
    // a problem.
    case network::protocol::LeaveCause::kOtherKind:
    case network::protocol::LeaveCause::kProblem:
      UMBRA_LOG_WARNING(kCluster, "{} left the run: {}", member.Name(), why);
      break;
  }
  return why;
}

Members::Members(network::transport::Listener& listener,
                 const network::protocol::Clock& clock)
    : listener_(&listener),
      clock_(&clock),
      accepting_([this](const std::stop_token& stop) { Accept(stop); }),
      watching_([this](const std::stop_token& stop) { Watch(stop); }),
      beating_([this](const std::stop_token& stop) { Beat(stop); }) {}

Members::~Members() {
  // The threads stop first. Each outbox stops as its Member goes, once its
  // closed connection has ended the send under way.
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
  // A render node that connected and was never taken up learns that the run is
  // over. It has nothing else to read, and would take the closed connection for
  // a coordinator node that crashed. Whether the message arrives matters to
  // nobody here.
  for (const network::transport::Link& link : connected_) {
    std::ignore = link.control->Send(MessageKind::kEnd, {});
    link.control->Close();
  }
  for (const std::unique_ptr<Member>& member : members_) {
    member->link.control->Close();
    base::machine::ForgetLiveWaits(member->figures.number);
  }
  for (const std::unique_ptr<Member>& member : leaving_) {
    member->link.control->Close();
  }
}

void Members::Accept(const std::stop_token& stop) {
  base::thread::ConfigureThread("accept");
  while (!stop.stop_requested()) {
    auto accepted = listener_->Accept(kAcceptWait);
    if (!accepted.has_value()) {
      UMBRA_LOG_WARNING(kCluster,
                        "No render node can join the run any more: the "
                        "listener failed: {}",
                        accepted.error().message());
      const std::scoped_lock lock(mutex_);
      listener_failure_ = accepted.error();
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

MemberEvent Members::Next() {
  UMBRA_ASSERT(begun_ == Begun::kYes,
               "the coordinator node begins the run among its render nodes "
               "before its first round, which sends them the run");
  std::deque<network::transport::Link> connected;
  {
    const std::scoped_lock lock(mutex_);
    connected.swap(connected_);
  }
  for (network::transport::Link& link : connected) {
    Admit(std::move(link));
  }
  ReapLeaving();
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
    if (member.silence.IsLong()) {
      return Silent(position);
    }
    WarnOfSlowStage(member, (*clock_)());
    return std::nullopt;
  }
  if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
    return Lost(position);
  }
  member.silence.Heard();
  return Received(position, *received);
}

MemberEvent Members::Lost(std::size_t position) {
  Member& member = *members_.at(position);
  std::string closed = member.Outbox().WhyClosed();
  std::string reason =
      closed.empty() ? std::string("its connection closed") : std::move(closed);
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
  Forget(position);
  lost_idle_ = LostIdle::kYes;
}

void Members::Forget(std::size_t position) {
  const Member& member = *members_.at(position);
  Unreach(member);
  // The close ends a send under way, which the outbox's end waits for.
  member.link.control->Close();
  base::machine::ForgetLiveWaits(member.figures.number);
  members_.erase(members_.begin() + static_cast<std::ptrdiff_t>(position));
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
  // The render node beats from the run on, so its silence counts from now. So
  // does the time that it is joining.
  auto member = std::make_unique<Member>(*clock_);
  member->link = std::move(link);
  member->figures.number = member->link.render_node;
  member->figures.host = member->link.host;
  // The outbox is watched, and drops what is left once the render node is let
  // go, since its connection is closed by then.
  using network::service::OutboxOptions;
  member->outbox.emplace(*member->link.control, *clock_,
                         OutboxOptions{
                             .peer = member->Name(),
                             .films = OutboxOptions::Films::kNone,
                             .sends = OutboxOptions::Sends::kWatched,
                             .at_end = OutboxOptions::AtEnd::kDropsPosted,
                         });
  member->joining_since = (*clock_)();
  // A send of the run that fails closes the connection. The next look at it
  // then forgets the render node, with the outbox's reason.
  Send(*member, run_);
  UMBRA_LOG_DEBUG(kCluster, "join: {} connected from {}, posted the run",
                  member->Name(),
                  network::transport::FormatEndpoint(member->link.peer));
  {
    const std::scoped_lock lock(reached_mutex_);
    reached_.push_back(member.get());
  }
  members_.push_back(std::move(member));
}

MemberEvent Members::Joining(std::size_t position,
                             const network::transport::Received& received) {
  const Member& member = *members_.at(position);
  if (received.kind == MessageKind::kBye) {
    LeaveJoining(position, received);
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

void Members::LeaveJoining(std::size_t position,
                           const network::transport::Received& bye) {
  const Member& member = *members_.at(position);
  const auto left = network::protocol::ReadBye(bye.payload);
  std::string reason = left.has_value() ? WhyOf(*left) : "no reason";
  if (left.has_value() &&
      left->cause == network::protocol::LeaveCause::kAsked) {
    UMBRA_LOG_INFO(kCluster, "{} left before it joined: {}", member.Name(),
                   reason);
    Forget(position);
    return;
  }
  if (left.has_value() &&
      left->cause == network::protocol::LeaveCause::kOtherKind) {
    UMBRA_LOG_INFO(kCluster, "{} takes no part in the run: {}", member.Name(),
                   reason);
    Forget(position);
    return;
  }
  UMBRA_LOG_WARNING(kCluster, "{} cannot take part in the run: {}",
                    member.Name(), reason);
  TurnAway(position, std::move(reason));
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
  ShowCompile(*members_.at(position), heard->compiling);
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
  member.origin = ready.origin;
  EndCompile(member, ready.compile_time);
  if (auto differs = contract::stage_identity::IdentityDifference(
          identity_, ready.identity)) {
    Refuse(position, *std::move(differs));
    return {};
  }
  // A send of kAccepted that fails closes the connection. The next look at
  // it then gives the render node, accepted, as lost.
  SendEmpty(member, MessageKind::kAccepted);
  const std::size_t devices = member.figures.devices.size();
  UMBRA_LOG_DEBUG(kCluster, "join: {}, accepted", JoinOf(member));
  UMBRA_LOG_INFO(kCluster, "Render node {} ({}) joined, with {} {}",
                 member.figures.number, member.figures.host, devices,
                 base::diagnostic::Plural(devices, "device", "devices"));
  member.state = Member::State::kAccepted;
  accepted_.push_back(&member);
  return {
      .kind = MemberEvent::Kind::kJoined,
      .member = &member,
      .received = {},
      .reason = {},
  };
}

void Members::Refuse(std::size_t position, std::string reason) {
  Member& member = *members_.at(position);
  UMBRA_LOG_DEBUG(kCluster, "join: {}, refused: {}", JoinOf(member), reason);
  UMBRA_LOG_WARNING(kCluster, "Refused {}: {}", member.Name(), reason);
  // The refusal is best effort. The run goes on without waiting for it, and
  // a refusal that fails only closes the connection sooner.
  Send(member, network::protocol::Refusal{.reason = reason});
  std::unique_ptr<Member> refused = Release(position, std::move(reason));
  {
    const std::scoped_lock lock(reached_mutex_);
    reached_.push_back(refused.get());
  }
  leaving_.push_back(std::move(refused));
}

void Members::TurnAway(std::size_t position, std::string reason) {
  const std::unique_ptr<Member> member = Release(position, std::move(reason));
  // The close ends a send under way, which the outbox's end waits for.
  member->link.control->Close();
}

std::unique_ptr<Member> Members::Release(std::size_t position,
                                         std::string reason) {
  const auto slot = members_.begin() + static_cast<std::ptrdiff_t>(position);
  std::unique_ptr<Member> member = std::move(*slot);
  members_.erase(slot);
  Unreach(*member);
  turned_away_.push_back({
      .number = member->figures.number,
      .host = member->figures.host,
      .reason = std::move(reason),
  });
  base::machine::ForgetLiveWaits(member->figures.number);
  return member;
}

void Members::ReapLeaving() {
  std::erase_if(leaving_, [this](const std::unique_ptr<Member>& member) {
    if (!member->Outbox().HasSent()) {
      return false;
    }
    Unreach(*member);
    member->link.control->Close();
    return true;
  });
}

void Members::Unreach(const Member& member) {
  const std::scoped_lock lock(reached_mutex_);
  std::erase(reached_, &member);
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

const Member* UMBRA_NULLABLE Members::Own() const {
  const auto own = std::ranges::find(
      accepted_, network::protocol::NodeOrigin::kForked, &Member::origin);
  return own != accepted_.end() ? *own : nullptr;
}

std::optional<base::core::Error> Members::ListenerFailure() {
  const std::scoped_lock lock(mutex_);
  return listener_failure_;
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

void Members::Lose(Member& member, std::string_view why) {
  UMBRA_LOG_WARNING(kCluster, "Lost {}: {}", member.Name(), why);
  member.figures.gone = std::string(why);
  Remove(member);
  lost_idle_ = LostIdle::kYes;
}

void Members::Remove(Member& member) {
  UMBRA_ASSERT(member.state == Member::State::kAccepted,
               "only a render node in the run leaves it: Next gives events "
               "of accepted render nodes alone, and looks at none gone");
  Unreach(member);
  member.state = Member::State::kGone;
  member.link.control->Close();
  base::machine::ForgetLiveDevices(member.figures.number);
  base::machine::ForgetLiveWaits(member.figures.number);
}

void Members::Beat(const std::stop_token& stop) {
  base::thread::ConfigureThread("heartbeat");
  auto next = (*clock_)() + network::protocol::kHeartbeatInterval;
  while (ShouldLookAgain(stop, kBeatPoll)) {
    const auto now = (*clock_)();
    if (now < next) {
      continue;
    }
    PostHeartbeats();
    next = now + network::protocol::kHeartbeatInterval;
  }
}

void Members::PostHeartbeats() {
  // A joining or leaving Member goes once it is out of reached_. So the
  // heartbeats are posted under the lock. A post never waits on a send.
  const std::scoped_lock lock(reached_mutex_);
  for (Member* const member : reached_) {
    SendEmpty(*member, MessageKind::kHeartbeat);
  }
}

void Members::SendEmpty(Member& member, MessageKind kind) {
  Post(member, [kind](network::transport::Connection& connection) {
    return connection.Send(kind, {});
  });
}

void Members::Post(Member& member, network::service::Outbox::Message message) {
  member.Outbox().Post(std::move(message));
}

void Members::Watch(const std::stop_token& stop) {
  base::thread::ConfigureThread("send watch");
  while (ShouldLookAgain(stop, kWatch)) {
    // A joining or leaving Member goes once it is out of reached_. So the
    // look runs under the lock. Watch never waits on a send.
    const std::scoped_lock lock(reached_mutex_);
    for (Member* const member : reached_) {
      member->Outbox().Watch();
    }
  }
}

void Members::End() {
  const std::vector<Member*> told = Listeners();
  for (Member* const member : told) {
    SendEmpty(*member, MessageKind::kEnd);
  }
  // Close must not cut a kEnd off. The outboxes send in parallel, so the
  // wait lasts as long as the slowest, at most kSilence of no progress.
  for (Member* const member : told) {
    member->Outbox().AwaitSent();
  }
}

std::vector<Member*> Members::Listeners() {
  std::vector<Member*> listeners;
  for (const std::unique_ptr<Member>& member : members_) {
    if (member->IsLive() || (member->state == Member::State::kJoining &&
                             member->Outbox().HasSent())) {
      listeners.push_back(member.get());
    }
  }
  return listeners;
}

void Members::Close() {
  {
    const std::scoped_lock lock(reached_mutex_);
    reached_.clear();
  }
  for (const std::unique_ptr<Member>& member : members_) {
    member->link.control->Close();
  }
  for (const std::unique_ptr<Member>& member : leaving_) {
    member->link.control->Close();
  }
}

}  // namespace umbra::coordinator::run
