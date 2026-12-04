// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How each end of a distributed render knows the other is still there
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md). This file owns
// the theory of heartbeats and silence; what the coordinator does with a
// render node it holds failed is in src/coordinator/members.h, and what a
// render node does when it loses its coordinator in
// include/umbra/remote/render_node.h.
//
// A machine can vanish with its connections open: its power cut, its cable
// pulled, its process stopped by a debugger. TCP says nothing of it until it
// has data to send and gives up retransmitting, which takes minutes (RFC
// 6298, RFC 9293, section 3.8.3), and an end that only waits to receive
// hears nothing at all. So each end sends a heartbeat on its control
// connection every kHeartbeatInterval, from a thread of its own, whatever
// else it is doing, and holds the other failed once it has heard nothing
// from it for kSilence: no heartbeat, no message of any kind. kSilence is
// five heartbeats, so that one late or lost on a busy link does not fail a
// peer that is alive, while a dead one is noticed within seconds rather
// than minutes. A heartbeat is a frame of a few bytes, nothing against the
// link (include/umbra/remote/protocol.h).
//
// An end hears a message only when it reads one, so it judges the silence
// only when a read has found nothing waiting: a reader that spent longer
// than kSilence on one message, a film on a slow link, finds the heartbeats
// sent meanwhile queued, and does not mistake its own delay for the peer's
// silence. Each end measures time with a Clock, the steady clock but in a
// test, which steps one of its own, so that a silence of seconds takes no
// seconds to test.
//
// A peer may also be heard and yet read nothing: its heartbeat runs on a
// thread of its own, while whatever should read its data connection has
// stopped. What is sent to it then fills the socket's buffers and stops,
// and a send blocks until TCP gives up, which, with the peer's
// acknowledgements still coming, it never does. So the coordinator also
// watches what it sends a worker: once something is to go out on the
// worker's data connection and no byte of it has left for kSilence, the
// worker is held failed, as a silent one is. Progress counts, not
// completion: a change set of gigabytes on a slow link that keeps moving
// fails no one, however long it takes.
//
// TCP keepalive is on as a backstop under both connections
// (include/umbra/cluster/tcp_transport.h): it ends a connection whose peer
// has gone even while nothing reads it.
//
// Sources: V. Paxson et al., "Computing TCP's Retransmission Timer", RFC
// 6298, IETF, 2011, https://www.rfc-editor.org/rfc/rfc6298. W. Eddy (ed.),
// "Transmission Control Protocol (TCP)", RFC 9293, IETF, 2022,
// https://www.rfc-editor.org/rfc/rfc9293, section 3.8.3.

#ifndef UMBRA_REMOTE_LIVENESS_H_
#define UMBRA_REMOTE_LIVENESS_H_

#include <chrono>
#include <cstdint>
#include <functional>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// How often each end sends a heartbeat on its control connection: a
// constant of umbra's, not an option.
inline constexpr std::chrono::seconds kHeartbeatInterval{1};

// How long an end hears nothing from the other before it holds it failed:
// a constant of umbra's, not an option.
inline constexpr std::chrono::seconds kSilence{5};

// What an end reads the time from: the steady clock, or a test's own.
using Clock = std::function<std::chrono::steady_clock::time_point()>;

// The steady clock, as a Clock.
[[nodiscard]] inline Clock SteadyClock() {
  return [] { return std::chrono::steady_clock::now(); };
}

// How long one end has heard nothing from the other, as the one thread
// that reads it sees it.
class SilenceWatch {
 public:
  // A watch that reads `clock`, which outlives it, and has just heard the
  // peer.
  explicit SilenceWatch(const Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : clock_(&clock), heard_((*clock_)()) {}

  // The peer has just been heard from.
  void Heard() { heard_ = (*clock_)(); }

  // Whether it has heard nothing for longer than kSilence.
  [[nodiscard]] bool IsLong() const { return (*clock_)() - heard_ > kSilence; }

 private:
  // See the constructor; never null.
  const Clock* clock_;
  // When the peer was last heard from.
  std::chrono::steady_clock::time_point heard_;
};

// Whether something is to go out to the other end, as a ProgressWatch
// looks at it.
enum class Backlog : std::uint8_t {
  // Nothing: every send has ended.
  kEmpty,
  // Something waits to go out, or is going out.
  kPending,
};

// How long a send to the other end has made no progress, as the one thread
// that watches it sees it, from time to time, while another sends.
class ProgressWatch {
 public:
  // A watch that reads `clock`, which outlives it, with nothing to send.
  explicit ProgressWatch(const Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : still_(clock) {}

  // Looks at the send: whether something is to go out, `backlog`, and how
  // many bytes the connection has `written` so far. The
  // time without progress runs from the first look that finds something
  // pending, and again from each that finds more written; so a watcher that
  // looks late mistakes no time of its own for the send's.
  void Look(Backlog backlog, std::uint64_t written) {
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
  // Times the stillness as a silence: "heard" whenever the send moves.
  SilenceWatch still_;
  // The backlog at the last look.
  Backlog backlog_ = Backlog::kEmpty;
  // The bytes written as of the last look.
  std::uint64_t written_ = 0;
};

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_LIVENESS_H_
