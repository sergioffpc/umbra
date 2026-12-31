// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How each end of a connection knows that the other is still there. This file
// owns the heartbeat, the silence that a missing heartbeat leaves, and the
// watch over sends that no longer move
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
//
// The problem. A coordinator node waits for the films of its render nodes, and
// a render node waits for passes. Either may wait for minutes. Meanwhile, the
// machine at the other end may lose its power, its network cable may be
// pulled, or the program there may hang. Whoever waits must find out. Otherwise
// the coordinator node waits forever for passes that nobody renders.
//
// The connection does not tell. It is a TCP connection: the operating systems
// of the two machines carry the bytes, and each confirms to the other what
// arrived. That goes wrong in two ways, and TCP reports neither in time:
//
// - The machine is gone. While neither end sends, no confirmation is due, and
//   TCP notices nothing. If there is something to send, TCP sends it again and
//   again, and waits longer after each try (RFC 6298, section 5). Its standard
//   advises at least 100 s before it gives up (RFC 9293, section 3.8.3).
// - The program hangs, or a debugger has stopped it. The operating system of
//   its machine still runs, and goes on confirming. For TCP, all is well.
//
// Heartbeats. So each end sends the other a heartbeat every second
// (kHeartbeatInterval): a tiny message that says "I am here". A thread of its
// own posts it, whatever else the program is doing. The other end holds the
// sender lost once it has heard nothing for more than 5 s (kSilence). Any
// message counts as a sign of life, not only a heartbeat. Here the cable is
// pulled after 3.5 s:
//
//   time, s     0    1    2    3    4    5    6    7    8
//   heard       ●    ●    ●    ●
//   silence                    ├────── 5 s of nothing ──┤ lost
//
// Why 5 s. One heartbeat that comes late on a busy link says nothing. Five in a
// row that do not come say that something is wrong. And 5 s is short beside
// the minutes of a frame.
//
// When it starts. A render node sends heartbeats from the moment it has the run
// (kRun, include/umbra/network/protocol/protocol.h), so also while it opens its
// stage. The coordinator node counts its silence from the moment it sends the
// run. The coordinator node's heartbeats to a render node follow the run, also
// before the render node is accepted. The render node counts the coordinator
// node's silence from the moment the run arrives.
//
// Whose silence. An end hears a message only when it reads it. Say the
// coordinator node spends 8 s on one piece of work. When it comes back, the
// heartbeats of those 8 s have arrived, and wait to be read. If it looked at
// the clock first, it would hold every render node lost. So an end judges the
// silence only when it has tried to read, and nothing was there. In the same
// way, a render node reads nothing while it opens its stage, and first reads
// the heartbeats of that time once the stage is open.
//
// Sends that do not move. A program may be heard and still be broken. Its
// thread for heartbeats runs, but the thread that should read has stopped. What
// the other end sends then piles up, first in the memory that the receiving
// machine keeps for the connection, then in that of the sending one. When both
// are full, a send waits. TCP lets it wait forever, as long as the machine
// answers that it has no room (RFC 9293, section 3.8.6.1).
//
// So the coordinator node also watches what it sends to each render node. When
// something is due to go out, and no byte of it has left for more than 5 s, it
// holds the render node lost. The watch asks whether bytes move, not whether
// the message is done. On a slow link, a message may take a minute, and as long
// as its bytes keep leaving, nobody is lost.
//
// After a loss. src/coordinator/run/members.h says what the coordinator node
// does with a render node it has lost.
// include/umbra/network/service/render_node.h says what a render node does
// without its coordinator node.
//
// TCP has a probe of its own for a connection on which nothing moves, called
// keepalive. umbra turns it on
// (include/umbra/network/transport/tcp_transport.h). It ends the connection to
// a machine that is gone, even when no thread reads the connection.
//
// The clock. Each end reads the time from a Clock. In a render, that is the
// steady clock, which never jumps. A test gives a clock of its own and moves it
// by hand, so that a silence of 5 s takes no time to test.
//
// Sources:
// - V. Paxson et al., "Computing TCP's Retransmission Timer", RFC 6298, IETF,
//   2011, https://www.rfc-editor.org/rfc/rfc6298; section 5, the wait that
//   doubles after each retransmission.
// - W. Eddy (ed.), "Transmission Control Protocol (TCP)", RFC 9293, IETF, 2022,
//   https://www.rfc-editor.org/rfc/rfc9293; section 3.8.3, when TCP gives up,
//   and section 3.8.6.1, the receiver with no room.

#pragma once

#include <chrono>
#include <cstdint>
#include <functional>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// How often each end sends a heartbeat on its connection. The user cannot
// change it.
inline constexpr std::chrono::seconds kHeartbeatInterval{1};

// How long an end hears nothing from the other before it holds the other
// lost. The user cannot change it.
inline constexpr std::chrono::seconds kSilence{5};

// What an end reads the time from: the steady clock, or a test's own.
using Clock = std::function<std::chrono::steady_clock::time_point()>;

// The steady clock, as a Clock.
[[nodiscard]] inline Clock SteadyClock() {
  return [] { return std::chrono::steady_clock::now(); };
}

// Measures how long one end has heard nothing from the other. Only the thread
// that reads the connection uses it.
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

// Measures for how long what goes out to the other end has not moved. One
// thread sends. Another, the watcher, looks from time to time at how many bytes
// have left.
class ProgressWatch {
 public:
  // A watch that reads `clock`, which outlives it, with nothing to send.
  explicit ProgressWatch(const Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : still_(clock) {}

  // Looks at the send. `backlog` says whether something is due to go out.
  // `written` is how many bytes the connection has written so far. The time
  // without progress starts at the first look that finds something pending. It
  // starts over at each look that finds more bytes written. So the time counts
  // from a look, never from before it, and a watcher that comes late does not
  // blame the send for its own delay.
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
  // Measures the time without progress. It counts as "heard" each look at
  // which bytes have left, or nothing was pending.
  SilenceWatch still_;
  // The backlog at the last look.
  Backlog backlog_ = Backlog::kEmpty;
  // The bytes written as of the last look.
  base::quantity::Bytes written_{0};
};

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
