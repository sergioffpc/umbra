// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator holds the render nodes of a run: see members.h.
//
// 1. The listener's thread accepts the connections, and hands each over.
// 2. Each round of Next first sends the run to the connections handed
//    over, which join from then on.
// 3. Then it looks at each connection in turn, from the one after the last
//    that had a message: an accepted render node's message, or its
//    connection lost, is the run's to deal with. A joining render node's
//    join is checked against the coordinator's identity, and accepted or
//    refused; its leave, or any other message, turns it away; a joining
//    render node lost is forgotten.
// 4. When no connection has anything, it rests kIdle before giving none.

#include "members.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/plural.h"
#include "umbra/core/safety.h"
#include "umbra/core/thread_setup.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/stage_identity.h"

namespace umbra::coordinator {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::cluster::ReceiveStatus;

// How long the listener waits for a connection before it looks again
// whether to stop.
constexpr std::chrono::milliseconds kAcceptWait{250};
// How long it rests when a wait ended at once with none, as an in-memory
// listener's does.
constexpr std::chrono::milliseconds kAcceptPause{5};
// How long Next rests when no connection has anything: short beside a
// round trip of a block request, which a render node sends before it runs
// out of passes.
constexpr std::chrono::milliseconds kIdle{1};

// `member`, which has joined, as the debug line of its join names it: its
// name, address and devices.
std::string JoinOf(const Member& member) {
  const std::size_t devices = member.figures.devices.size();
  return std::format("{}, {}, {} {}", member.Name(),
                     cluster::FormatEndpoint(member.link.peer), devices,
                     core::Plural(devices, "device", "devices"));
}

}  // namespace

std::string Member::Name() const {
  return std::format("render node {} ({})", figures.number,
                     figures.host.empty() ? "joining" : figures.host);
}

Members::Members(cluster::Listener& listener, remote::RunMessage run,
                 render::StageIdentity identity)
    : listener_(&listener),
      run_(std::move(run)),
      identity_(std::move(identity)),
      accepting_([this](const std::stop_token& stop) { Accept(stop); }) {}

Members::~Members() {
  accepting_.request_stop();
  if (accepting_.joinable()) {
    accepting_.join();
  }
  for (const std::unique_ptr<Member>& member : members_) {
    member->link.control->Close();
  }
}

void Members::Accept(const std::stop_token& stop) {
  core::ConfigureThread("accept");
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

std::expected<MemberEvent, core::Error> Members::Next() {
  std::deque<cluster::Link> connected;
  {
    const std::scoped_lock lock(mutex_);
    if (failed_.has_value()) {
      return std::unexpected(*failed_);
    }
    connected.swap(connected_);
  }
  for (cluster::Link& link : connected) {
    Admit(std::move(link));
  }
  for (std::size_t tried = 0; tried < members_.size(); ++tried) {
    const std::size_t index = (next_ + tried) % members_.size();
    const auto received =
        members_.at(index)->link.control->Receive(std::chrono::milliseconds(0));
    if (received.has_value() && received->status == ReceiveStatus::kTimedOut) {
      continue;
    }
    next_ = index + 1;
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      return Lost(index);
    }
    return Received(index, *received);
  }
  std::this_thread::sleep_for(kIdle);
  return MemberEvent{};
}

MemberEvent Members::Lost(std::size_t index) {
  Member& member = *members_.at(index);
  if (member.state == Member::State::kAccepted) {
    return {
        .kind = MemberEvent::Kind::kLost,
        .member = &member,
        .received = {},
    };
  }
  UMBRA_LOG_WARNING(kCluster, "Lost {} before it joined", member.Name());
  members_.erase(members_.begin() + static_cast<std::ptrdiff_t>(index));
  return {};
}

MemberEvent Members::Received(std::size_t index,
                              const cluster::Received& received) {
  Member& member = *members_.at(index);
  if (member.state == Member::State::kAccepted) {
    return {
        .kind = MemberEvent::Kind::kMessage,
        .member = &member,
        .received = received,
    };
  }
  return Joining(index, received);
}

void Members::Admit(cluster::Link link) {
  auto member = std::make_unique<Member>();
  member->link = std::move(link);
  member->figures.number = member->link.session;
  if (auto sent = remote::Send(*member->link.control, run_);
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "join: {}, the run not sent: {}", member->Name(),
                    sent.error().message());
    return;
  }
  UMBRA_LOG_DEBUG(kCluster, "join: {} connected from {}, sent the run",
                  member->Name(), cluster::FormatEndpoint(member->link.peer));
  members_.push_back(std::move(member));
}

MemberEvent Members::Joining(std::size_t index,
                             const cluster::Received& received) {
  const Member& member = *members_.at(index);
  if (received.kind == MessageKind::kLeave) {
    const auto left = remote::ReadLeave(received.payload);
    std::string reason = left.has_value() ? left->reason : "no reason";
    UMBRA_LOG_WARNING(kCluster, "{} cannot take part in the run: {}",
                      member.Name(), reason);
    TurnAway(index, std::move(reason));
    return {};
  }
  if (received.kind != MessageKind::kJoin) {
    std::string reason = std::format("a {} message instead of joining",
                                     cluster::MessageKindName(received.kind));
    UMBRA_LOG_WARNING(kCluster, "Turned {} away: {}", member.Name(), reason);
    TurnAway(index, std::move(reason));
    return {};
  }
  auto join = remote::ReadJoin(received.payload);
  if (!join.has_value()) {
    UMBRA_LOG_WARNING(kCluster, "Turned {} away: {}", member.Name(),
                      join.error().message());
    TurnAway(index, std::string(join.error().message()));
    return {};
  }
  return Join(index, *std::move(join));
}

MemberEvent Members::Join(std::size_t index, remote::NodeJoin join) {
  Member& member = *members_.at(index);
  member.figures.host = std::move(join.host);
  member.figures.devices = std::move(join.devices);
  member.figures.load_time = join.load_time;
  if (auto differs = render::IdentityDifference(identity_, join.identity)) {
    Refuse(index, *std::move(differs));
    return {};
  }
  if (auto sent = member.link.control->Send(MessageKind::kAccepted, {});
      !sent.has_value()) {
    UMBRA_LOG_WARNING(kCluster, "Lost {} as it joined: {}", member.Name(),
                      sent.error().message());
    members_.erase(members_.begin() + static_cast<std::ptrdiff_t>(index));
    return {};
  }
  const std::size_t devices = member.figures.devices.size();
  UMBRA_LOG_DEBUG(kCluster, "join: {}, accepted", JoinOf(member));
  UMBRA_LOG_INFO(kCluster, "Render node {} ({}) joined, with {} {}",
                 member.figures.number, member.figures.host, devices,
                 core::Plural(devices, "device", "devices"));
  member.state = Member::State::kAccepted;
  accepted_.push_back(&member);
  return {
      .kind = MemberEvent::Kind::kJoined,
      .member = &member,
      .received = {},
  };
}

void Members::Refuse(std::size_t index, std::string reason) {
  const Member& member = *members_.at(index);
  UMBRA_LOG_DEBUG(kCluster, "join: {}, refused: {}", JoinOf(member), reason);
  UMBRA_LOG_WARNING(kCluster, "Refused {}: {}", member.Name(), reason);
  if (auto sent =
          remote::Send(*member.link.control, remote::Refusal{.reason = reason});
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "the refusal not sent: {}",
                    sent.error().message());
  }
  TurnAway(index, std::move(reason));
}

void Members::TurnAway(std::size_t index, std::string reason) {
  Member& member = *members_.at(index);
  turned_away_.push_back({
      .number = member.figures.number,
      .host = member.figures.host,
      .reason = std::move(reason),
  });
  member.link.control->Close();
  members_.erase(members_.begin() + static_cast<std::ptrdiff_t>(index));
}

Member* UMBRA_NULLABLE Members::Find(std::uint32_t number) const {
  for (Member* const member : accepted_) {
    if (member->figures.number == number) {
      return member;
    }
  }
  return nullptr;
}

void Members::End() {
  for (Member* const member : accepted_) {
    if (auto sent = member->link.control->Send(MessageKind::kEnd, {});
        !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "the end not sent to {}: {}", member->Name(),
                      sent.error().message());
    }
  }
  Close();
}

void Members::Close() {
  for (const std::unique_ptr<Member>& member : members_) {
    member->link.control->Close();
  }
}

}  // namespace umbra::coordinator
