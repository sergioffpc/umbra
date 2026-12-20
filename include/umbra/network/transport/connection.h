// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One connection between a coordinator node and a render node. It carries
// messages in both directions, each framed by its length and its kind
// (include/umbra/network/transport/frame.h). A subclass moves the stream of
// bytes under it: a TCP socket
// (include/umbra/network/transport/tcp_transport.h), or memory in the tests
// (tests/network/transport/in_memory_transport.h). This file writes the
// framing, the locks and the figures once, so every transport frames alike.
//
// Figures. Each connection counts what crosses it, so that a slow link
// shows. It counts:
//
// - the messages and bytes sent and received;
// - the time Send spends writing, waiting for room in the socket's buffer
//   included;
// - the time Receive spends reading a message, from its first byte to its
//   last;
// - the time a send stalls on a full socket buffer, waiting for room.
//
// The time Receive waits for a message to begin is idle, not transfer, and
// is not counted. The counts are relaxed atomics. Any thread reads them at
// any time. They cost a few additions and two reads of the clock per
// message.
//
// The process also sums the bytes and the stalls of all its connections
// (ProcessLinkFigures). The live progress shows them as the cluster link
// (docs/adr/0074-the-progress-shows-the-machines-io.md).
//
// The connection counts each byte sent as it leaves, in the middle of a
// message too. So a blocked send shows whether it still moves. A send
// whose count stands still has a peer that reads nothing.
//
// A transport with a link under it also gives the link's state, as its
// kernel keeps it. A run's hints read that state once per phase
// (docs/adr/0025-a-run-ends-with-measured-hints.md).

#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <span>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/network/transport/frame.h"
#include "umbra/network/transport/message.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::transport {

// What a Receive found.
enum class ReceiveStatus : std::uint8_t {
  // A whole message.
  kMessage,
  // No whole message within the time given. The connection keeps the part
  // that arrived for the next Receive.
  kTimedOut,
  // Either end closed the connection between two messages. Nothing more
  // arrives on it.
  kClosed,
};

// What a Receive gives: a message, viewed in place, or why there is none.
struct Received {
  // A message, a timeout or the end of the connection. Only kMessage fills
  // kind and payload.
  ReceiveStatus status = ReceiveStatus::kTimedOut;
  // The message's kind when status is kMessage, and kNone otherwise.
  MessageKind kind = MessageKind::kNone;
  // The message's payload when status is kMessage. It lives in the
  // connection's buffer, and stays valid until the connection's next
  // Receive.
  std::span<const std::byte> payload;
};

// Is the tag of the messages a connection sends or receives.
struct Message {
  using Rep = std::uint64_t;
};

// How many messages crossed a connection.
using MessageCount = base::quantity::Count<Message>;

// What has crossed a connection since it opened. The figures include the
// greetings and every frame's header.
struct ConnectionFigures {
  // The messages that Send wrote whole.
  MessageCount sent_messages;
  // The bytes that Send has written, headers included. Each byte counts as
  // it leaves. So the count includes the bytes of a message still on its
  // way, and of a Send that failed. Over TCP, a byte leaves once the
  // socket's buffer takes it.
  base::quantity::Bytes sent_bytes{0};
  // The time spent in Send, from its first byte to its last, failed Sends
  // included. Over TCP, it is mostly the wait for room in the socket's
  // buffer, once the link or the peer falls behind.
  std::chrono::nanoseconds send_time{0};
  // The messages that Receive returned whole.
  MessageCount received_messages;
  // The bytes that Receive read, headers included.
  base::quantity::Bytes received_bytes{0};
  // The time spent in Receive while a message arrived, from its first byte
  // to its last. It is the transfer, without the wait for it to begin.
  std::chrono::nanoseconds receive_time{0};
  // The time Send waited for room in a full socket buffer. A stall counts
  // while it lasts, a slice at a time, not only once it ends.
  std::chrono::nanoseconds send_stalled{0};
};

// What has crossed every connection of this process since it started,
// summed over the connections, open or closed.
struct ProcessLinkFigures {
  // The bytes sent, as ConnectionFigures counts them.
  base::quantity::Bytes sent_bytes{0};
  // The bytes received, as ConnectionFigures counts them.
  base::quantity::Bytes received_bytes{0};
  // The time sends stalled on a full socket buffer, summed. Sends of
  // several connections may stall at once, so the sum may exceed the wall
  // time.
  std::chrono::nanoseconds send_stalled{0};
};

// Returns the figures of every connection of this process. Cheap, and
// safe from any thread.
[[nodiscard]] ProcessLinkFigures ReadProcessLinkFigures();

// The state of the link under a connection. The kernel keeps it for the
// socket (TCP_INFO, tcp(7)), and limits the socket's buffers. TCP sends a
// stream as segments. It retransmits a segment, sends it again, when the
// segment's acknowledgement does not come back in time. A healthy link
// retransmits almost none. A share of retransmitted segments means a link
// that drops or corrupts them, or a path whose MTU is smaller than its ends
// believe.
struct LinkFigures {
  // The segments sent since the connection opened, retransmissions
  // included.
  base::quantity::SegmentCount segments_sent;
  // The segments sent again.
  base::quantity::SegmentCount segments_retransmitted;
  // The kernel's smoothed round trip.
  std::chrono::microseconds round_trip{0};
  // The largest that a connection's send buffer may grow on this machine,
  // under the kernel's limits. include/umbra/network/transport/
  // tcp_transport.h says which limits. None when they cannot be read.
  std::optional<base::quantity::Bytes> send_buffer_ceiling;
  // The largest that a connection's receive buffer may grow, as for
  // send_buffer_ceiling.
  std::optional<base::quantity::Bytes> receive_buffer_ceiling;
};

// A framed connection. One thread may Send while another Receives. Sends
// from several threads take turns, a message at a time, and so do
// Receives. Any thread may call Close, at any time.
class Connection {
 public:
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;
  Connection(Connection&&) = delete;
  Connection& operator=(Connection&&) = delete;
  virtual ~Connection() = default;

  // Sends a message of `kind` whose payload is `payload`, whole. Fails as
  // follows:
  // - kInvalidArgument for a value that is not a kind, or a payload beyond
  //   the kind's MaxPayload. Nothing is sent.
  // - kPeerGone when the peer closed or reset the connection.
  // - kUnavailable when this end had closed it, or it fails otherwise.
  // After kPeerGone or kUnavailable the connection is closed. A Close
  // during the Send fails it with either code.
  [[nodiscard]] std::expected<void, base::core::Error> Send(
      MessageKind kind, std::span<const std::byte> payload);
  // Sends one message whose payload is `parts`, one after the other,
  // without copying them together. Fails as Send does.
  [[nodiscard]] std::expected<void, base::core::Error> SendParts(
      MessageKind kind, std::span<const std::span<const std::byte>> parts);
  // Waits at most `timeout` for the next message to be whole. A timeout of
  // 0 only takes what has arrived. A transport in memory never waits. Fails
  // as follows, and closes the connection each way:
  // - kPeerGone when the connection is reset, or closes in the middle of a
  //   message;
  // - kOutOfRange for a frame whose header is invalid;
  // - kUnavailable when it fails otherwise.
  [[nodiscard]] std::expected<Received, base::core::Error> Receive(
      std::chrono::milliseconds timeout) UMBRA_LIFETIMEBOUND;
  // Closes the connection at both ends. A Send or Receive blocked on it
  // returns, and every later one finds it closed. Never fails. A second
  // call does nothing.
  void Close();

  // The figures so far. Cheap, and safe from any thread.
  [[nodiscard]] ConnectionFigures figures() const;

  // The state of the link now, read from any thread. It costs a few system
  // calls, so a caller reads it once per phase. None for a transport with
  // no link, such as the one in memory.
  [[nodiscard]] virtual std::optional<LinkFigures> link() const;

 protected:
  Connection() = default;

  // Counts `time` that a send of this connection stalled on a full socket
  // buffer. The transport calls it as the stall goes on.
  void CountStall(std::chrono::nanoseconds time);

  // Whether the next WriteSome ends its message. A transport that gathers
  // bytes then knows when to send them.
  enum class Flush : std::uint8_t {
    // More bytes of the message follow.
    kMore,
    // The message is whole: send it now.
    kNow,
  };

  // What a ReadSome found.
  enum class Stream : std::uint8_t {
    // Bytes arrived.
    kBytes,
    // Nothing arrived within the time given.
    kQuiet,
    // The stream ended: the peer, or this end, closed it.
    kEnded,
  };

  // What a ReadSome gives: how many bytes it read, or why it read none.
  struct Chunk {
    // Bytes, quiet or ended. Only kBytes has a nonzero `bytes`.
    Stream stream = Stream::kQuiet;
    // How many bytes arrived: at least 1 when stream is kBytes.
    base::quantity::Bytes bytes{0};
  };

 private:
  // Writes the first bytes of `bytes`, at least one, and gives how many. It
  // waits for room as long as it takes. `bytes` is never empty. Fails with
  // kPeerGone when the peer closed or reset the stream, and with
  // kUnavailable when it fails otherwise. When Shut ends the stream, it
  // fails with either code.
  [[nodiscard]] virtual std::expected<std::size_t, base::core::Error> WriteSome(
      std::span<const std::byte> bytes, Flush flush) = 0;
  // Reads what has arrived into `into`, at least one byte. It waits at most
  // `wait` for the first byte. Fails with kPeerGone when the peer reset the
  // stream, and with kUnavailable when it fails otherwise.
  [[nodiscard]] virtual std::expected<Chunk, base::core::Error> ReadSome(
      std::span<std::byte> into, std::chrono::nanoseconds wait) = 0;
  // Closes the stream at both ends, and wakes a WriteSome or ReadSome
  // blocked on it. Close calls it once, from any thread.
  virtual void Shut() = 0;

  // Writes every byte of `bytes`, one WriteSome after another, under
  // send_mutex_. It counts each byte as it leaves.
  [[nodiscard]] std::expected<void, base::core::Error> WriteAll(
      std::span<const std::byte> bytes, Flush flush)
      UMBRA_REQUIRES(send_mutex_);
  // Writes a message's header, then its parts, under send_mutex_.
  [[nodiscard]] std::expected<void, base::core::Error> WriteMessage(
      MessageKind kind, base::quantity::Bytes length,
      std::span<const std::span<const std::byte>> parts)
      UMBRA_REQUIRES(send_mutex_);
  // Reads into reader_ under receive_mutex_. It stops when the message is
  // whole, the stream ends or `deadline` passes.
  [[nodiscard]] std::expected<Received, base::core::Error> ReadMessage(
      std::chrono::steady_clock::time_point deadline)
      UMBRA_REQUIRES(receive_mutex_);

  // The outcome of a Receive whose ReadSome found `stream`, kQuiet or
  // kEnded, before the message was whole. The outcome is a timeout, the end
  // of the connection between two messages, or an error within a message.
  [[nodiscard]] std::expected<Received, base::core::Error> Stopped(
      Stream stream) const UMBRA_REQUIRES(receive_mutex_);

  // Makes Sends take turns, so that messages never interleave.
  std::mutex send_mutex_;
  // Makes Receives take turns, since they share reader_.
  std::mutex receive_mutex_;
  // The message being received. It also holds the last message returned,
  // until the next Receive.
  FrameReader reader_ UMBRA_GUARDED_BY(receive_mutex_);
  // Set by the first Close.
  std::atomic<bool> closed_{false};
  // See ConnectionFigures. The times are in nanoseconds.
  std::atomic<std::uint64_t> sent_messages_{0};
  // See ConnectionFigures.
  std::atomic<std::uint64_t> sent_bytes_{0};
  // See ConnectionFigures.
  // NOLINTNEXTLINE(umbra-unit-time): std::atomic sums a count.
  std::atomic<std::int64_t> send_nanoseconds_{0};
  // See ConnectionFigures.
  std::atomic<std::uint64_t> received_messages_{0};
  // See ConnectionFigures.
  std::atomic<std::uint64_t> received_bytes_{0};
  // See ConnectionFigures.
  // NOLINTNEXTLINE(umbra-unit-time): std::atomic sums a count.
  std::atomic<std::int64_t> receive_nanoseconds_{0};
  // See ConnectionFigures.
  // NOLINTNEXTLINE(umbra-unit-time): std::atomic sums a count.
  std::atomic<std::int64_t> stalled_nanoseconds_{0};
};

}  // namespace umbra::network::transport

UMBRA_ASSUME_NONNULL_END
