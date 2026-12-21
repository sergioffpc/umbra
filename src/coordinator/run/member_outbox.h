// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The member outbox sends what the coordinator node sends one render node,
// from its admission on, on a thread of that render node's own. Two threads
// post to it: the coordinator node's thread, and the heartbeat thread. Neither
// sends itself, so neither waits on a send.
//
// A render node may read nothing while its heartbeats still come
// (include/umbra/network/protocol/liveness.h). A send to it then stalls once
// the socket's buffers fill. Only that render node's outbox thread waits on
// the stalled send. Every other render node's messages and heartbeats go on
// leaving on time. Without that, the other render nodes would hear nothing
// for as long as the send stalls, and would hold the coordinator node lost.
//
//   coordinator node's thread ──post──►  outbox 1 ──► render node 1
//   heartbeat thread          ──post──►  outbox 2 ──► render node 2 (stalled)
//                                        outbox 3 ──► render node 3
//
// The watchdog thread looks at each outbox (Watch). It closes the
// connection once something has waited to go out for kSilence with no byte
// written. Closing ends the stalled send, and the render node is lost.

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

// The sends to one render node, as the file's description says.
// Every method is thread-safe. The outbox's own thread sends what is
// posted, in order, one whole message at a time.
class MemberOutbox {
 public:
  // Sends on `connection`, to the render node that `name` names in the log.
  // `clock` times the sends for Watch. `connection` and `clock` outlive the
  // outbox. Starts now the thread that sends.
  MemberOutbox(
      network::transport::Connection& connection UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const network::protocol::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::string name);
  MemberOutbox(const MemberOutbox&) = delete;
  MemberOutbox& operator=(const MemberOutbox&) = delete;
  MemberOutbox(MemberOutbox&&) = delete;
  MemberOutbox& operator=(MemberOutbox&&) = delete;
  // Stops the outbox's thread once the send under way ends, and drops what
  // is still posted. A send stalled on a connection that nobody closes
  // stalls the destructor too. So the connection is closed first.
  ~MemberOutbox() UMBRA_EXCLUDES(mutex_);

  // A message to send. It sends itself on the connection it is given, and
  // fails as Connection::Send does.
  using Message = std::function<std::expected<void, base::core::Error>(
      network::transport::Connection&)>;

  // Has the outbox's thread send `message` after those posted before it,
  // and returns at once. A send that fails closes the connection, and
  // WhyClosed then says why.
  void Post(Message message) UMBRA_EXCLUDES(mutex_);

  // Waits until every message posted so far has gone, or failed. A send
  // that stalls holds the wait until Watch ends it.
  void AwaitSent() UMBRA_EXCLUDES(mutex_);

  // Whether every message posted so far has gone, or failed. Unlike
  // AwaitSent, it never waits.
  [[nodiscard]] bool HasSent() const UMBRA_EXCLUDES(mutex_);

  // Looks at the sends, as the watchdog does every so often. Closes the
  // connection once something has been due to go out for kSilence with no
  // byte written (network::protocol::ProgressWatch).
  void Watch() UMBRA_EXCLUDES(mutex_);

  // Why the connection was closed under the render node: a send failed, or
  // made no progress. Empty while no send has failed.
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
  // How long the sends have made no progress, as of Watch's last look.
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
