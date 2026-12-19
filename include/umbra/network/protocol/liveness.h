// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How each end of a distributed render knows the other is still there
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md). This file owns
// the theory of heartbeats and silence. What the coordinator node does with a
// render node it holds failed is in src/coordinator/run/members.h. What a
// render node does when it loses its coordinator node is in
// include/umbra/network/service/render_node.h.
//
// Why heartbeats. A machine can vanish with its connections open: its power
// cut, its cable pulled, its process stopped by a debugger. TCP says nothing
// of it until it has data to send and gives up retransmitting. That takes
// minutes (RFC 6298; RFC 9293, section 3.8.3). An end that only waits to
// receive hears nothing at all.
//
// So each end sends a heartbeat on its control connection every
// kHeartbeatInterval. It sends from a thread of its own, whatever else it is
// doing. An end holds the other failed once it has heard nothing from it for
// kSilence: no heartbeat, and no message of any kind. kSilence is five
// heartbeats. So one heartbeat late or lost on a busy link does not fail a
// peer that is alive. A dead peer is still noticed within seconds rather
// than minutes. A heartbeat is a message of a few bytes, nothing against the
// link (include/umbra/network/protocol/protocol.h).
//
// Judging the silence. An end hears a message only when it reads one. So
// the end judges the silence only when a read has found nothing waiting.
// Take a reader that spent longer than kSilence on one message, such as a
// partial film on a slow link. It finds the heartbeats sent meanwhile
// queued. So it does not mistake its own delay for the peer's silence.
//
// Each end reads the time from a Clock. The Clock is the steady clock, except
// in a test, which steps a clock of its own. So a silence of seconds takes
// no seconds to test.
//
// Watching the sends. A peer may be heard and yet read nothing. Its
// heartbeat runs on a thread of its own, while the code that should read the
// rest of its connection has stopped. What is sent to the peer then fills
// the socket's buffers and stops. A send then blocks until TCP gives up. TCP
// never gives up, since the peer's acknowledgements still come. So the
// coordinator node also watches what it sends a render node. Something may be
// due to go out on the render node's connection while no byte of it has left
// for kSilence. The coordinator node then holds the render node failed, as it
// does a silent one. Progress counts, not completion. A send on a slow link
// that keeps moving fails no one, however long it takes.
//
// TCP keepalive is on as a backstop under the connection
// (include/umbra/network/transport/tcp_transport.h). It ends a connection whose
// peer has gone, even while nothing reads the connection.
//
// Sources:
//
// - V. Paxson et al., "Computing TCP's Retransmission Timer", RFC 6298,
//   IETF, 2011, https://www.rfc-editor.org/rfc/rfc6298.
// - W. Eddy (ed.), "Transmission Control Protocol (TCP)", RFC 9293, IETF,
//   2022, https://www.rfc-editor.org/rfc/rfc9293, section 3.8.3.

#pragma once

#include <chrono>
#include <cstdint>
#include <functional>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// How often each end sends a heartbeat on its connection. It is a constant
// of umbra's, not an option.
inline constexpr std::chrono::seconds kHeartbeatInterval{1};

// How long an end hears nothing from the other before it holds the other
// failed. It is a constant of umbra's, not an option.
inline constexpr std::chrono::seconds kSilence{5};

// What an end reads the time from: the steady clock, or a test's own.
using Clock = std::function<std::chrono::steady_clock::time_point()>;

// The steady clock, as a Clock.
[[nodiscard]] inline Clock SteadyClock() {
  return [] { return std::chrono::steady_clock::now(); };
}

// How long one end has heard nothing from the other. One thread, the one
// that reads the connection, uses it.
class SilenceWatch {
 public:
  // A watch that reads `clock`, which outlives it. The watch starts as if
  // it has just heard the peer.
  explicit SilenceWatch(const Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : clock_(&clock), heard_((*clock_)()) {}

  // The peer has just been heard from.
  void Heard() { heard_ = (*clock_)(); }

  // Whether the watch has heard nothing for longer than kSilence.
  [[nodiscard]] bool IsLong() const { return (*clock_)() - heard_ > kSilence; }

 private:
  // See the constructor; never null.
  const Clock* clock_;
  // When the peer was last heard from.
  std::chrono::steady_clock::time_point heard_;
};

// Whether something is due to go out to the other end, as a ProgressWatch
// sees it.
enum class Backlog : std::uint8_t {
  // Nothing: every send has ended.
  kEmpty,
  // Something waits to go out, or is going out.
  kPending,
};

// How long a send to the other end has made no progress. One thread sends.
// Another thread, the watcher, looks at the send from time to time.
class ProgressWatch {
 public:
  // A watch that reads `clock`, which outlives it, with nothing to send.
  explicit ProgressWatch(const Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : still_(clock) {}

  // Looks at the send. `backlog` says whether something is due to go out.
  // `written` is how many bytes the connection has written so far. The time
  // without progress runs from the first look that finds something pending.
  // It runs again from each look that finds more bytes written. So a
  // watcher that looks late mistakes no time of its own for the send's.
  void Look(Backlog backlog, base::quantity::Bytes written) {
    if (backlog == Backlog::kEmpty || backlog_ == Backlog::kEmpty ||
        written != written_) {
      still_.Heard();
    }
    backlog_ = backlog;
    written_ = written;
  }

  // Whether something has been pending, with no byte written, for longer
  // than kSilence, as of the last look.
  [[nodiscard]] bool IsLong() const {
    return backlog_ == Backlog::kPending && still_.IsLong();
  }

 private:
  // Times the stillness as a silence. The watch "hears" the send whenever
  // the send moves.
  SilenceWatch still_;
  // The backlog at the last look.
  Backlog backlog_ = Backlog::kEmpty;
  // The bytes written as of the last look.
  base::quantity::Bytes written_{0};
};

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
