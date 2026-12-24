// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The outbox of a render node: what the coordinator node sends to it, and the
// thread that sends it. There is one per render node. This file owns it.
//
// The problem. What a program sends waits in the memory that the operating
// systems at both ends keep for the connection. When the other end stops
// reading, that memory fills up, and the next send waits
// (include/umbra/network/protocol/liveness.h). A render node can be in that
// state while its heartbeats still come, since another of its threads sends
// them. If the coordinator node's thread sent, it would wait there, and answer
// no other render node. If the heartbeat thread sent, the others would get no
// more heartbeats. After 5 s, all of them would hold the coordinator node lost,
// because of one that is stuck.
//
// The solution. Each render node has a queue and a thread of its own. The
// coordinator node's thread and the heartbeat thread only put messages in the
// queue, which takes no time. The outbox's thread sends them, one after
// another, and may wait:
//
//   coordinator node's thread ─┐      ┌─▶ outbox 1 ─▶ render node 1
//                              ├─post─┼─▶ outbox 2 ─▶ render node 2, stuck
//   heartbeat thread ──────────┘      └─▶ outbox 3 ─▶ render node 3
//
// Render nodes 1 and 3 get all their messages on time.
//
// The way out. Render node 2 must not stay stuck forever. A third thread, the
// send watch (src/coordinator/run/members.h), looks at each outbox ten times
// per second. When something is due to go out and no byte has left for more
// than 5 s, the outbox closes its connection. The send then fails, and the
// render node is lost.

#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The sends to one render node, as the file's description says. Every method is
// thread-safe. The messages leave in the order in which they are posted, one
// whole message at a time.
class MemberOutbox {
 public:
  // Sends on `connection`. `name` names the render node in the log. `clock`
  // times the sends for Watch. `connection` and `clock` outlive the outbox. The
  // thread that sends starts now.
  MemberOutbox(
      network::transport::Connection& connection UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const network::protocol::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::string name);
  MemberOutbox(const MemberOutbox&) = delete;
  MemberOutbox& operator=(const MemberOutbox&) = delete;
  MemberOutbox(MemberOutbox&&) = delete;
  MemberOutbox& operator=(MemberOutbox&&) = delete;
  // Stops the outbox's thread once the send under way ends, and drops the
  // messages still in the queue. A stuck send would hold the destructor up. So
  // the caller closes the connection first, which ends the send.
  ~MemberOutbox() UMBRA_EXCLUDES(mutex_);

  // A message to send: a function that sends it on the connection it is given,
  // and fails as Connection::Send does.
  using Message = std::function<std::expected<void, base::core::Error>(
      network::transport::Connection&)>;

  // Puts `message` in the queue, and returns at once. When its send fails, the
  // outbox closes the connection, and WhyClosed says why.
  void Post(Message message) UMBRA_EXCLUDES(mutex_);

  // Waits until every message posted so far has gone, or failed. When a send is
  // stuck, Watch ends the wait.
  void AwaitSent() UMBRA_EXCLUDES(mutex_);

  // Whether every message posted so far has gone, or failed. Unlike
  // AwaitSent, it never waits.
  [[nodiscard]] bool HasSent() const UMBRA_EXCLUDES(mutex_);

  // Looks at how many bytes have left. Closes the connection once something has
  // been due to go out for more than kSilence with no byte written
  // (network::protocol::ProgressWatch). The send watch calls it every so often.
  void Watch() UMBRA_EXCLUDES(mutex_);

  // Why the outbox closed the connection: a send failed, or did not move. Empty
  // while it has not.
  [[nodiscard]] std::string WhyClosed() const UMBRA_EXCLUDES(mutex_);

 private:
  // Whether the outbox is being destroyed. Then its thread stops.
  enum class Stopping : std::uint8_t { kNo, kYes };
  // Whether the outbox's thread is sending a message taken from posted_.
  enum class Sending : std::uint8_t { kNo, kYes };

  // The outbox's thread. Sends what is posted, in order, until the outbox
  // stops.
  void SendPosted() UMBRA_EXCLUDES(mutex_);
  // Waits for a message, and takes the first one posted. Returns none once
  // the outbox stops.
  [[nodiscard]] std::optional<Message> AwaitPosted() UMBRA_EXCLUDES(mutex_);
  // Ends the send that gave `sent`. A failed send keeps its reason for
  // WhyClosed, and closes the connection.
  void Sent(const std::expected<void, base::core::Error>& sent)
      UMBRA_EXCLUDES(mutex_);

  network::transport::Connection* connection_;
  // How the log names the render node.
  std::string name_;
  // Guards what follows.
  mutable std::mutex mutex_;
  // The messages posted and not yet taken by the outbox's thread, in order.
  std::deque<Message> posted_ UMBRA_GUARDED_BY(mutex_);
  // See Sending.
  Sending sending_ UMBRA_GUARDED_BY(mutex_) = Sending::kNo;
  // For how long nothing of the sends has moved, as of Watch's last look.
  network::protocol::ProgressWatch progress_ UMBRA_GUARDED_BY(mutex_);
  // See WhyClosed.
  std::string closed_ UMBRA_GUARDED_BY(mutex_);
  // See Stopping.
  Stopping stopping_ UMBRA_GUARDED_BY(mutex_) = Stopping::kNo;
  // Signalled when a message is posted or sent, or the outbox stops. It
  // waits on mutex_ itself.
  std::condition_variable_any changed_;
  // The outbox's thread. It is the last member, so it starts once the rest
  // is made.
  std::jthread sender_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
