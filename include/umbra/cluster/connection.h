// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One connection between a coordinator and a render node: messages in both
// directions, each framed by its length and its kind
// (include/umbra/cluster/frame.h), over a stream of bytes that a subclass
// moves, a TCP socket (include/umbra/cluster/tcp_transport.h) or memory
// (include/umbra/cluster/in_memory_transport.h). The framing, the locks and
// the figures are written once, here, so every transport frames alike.
//
// Each connection counts what crosses it, so that a slow link shows: the
// messages and bytes sent and received, the time Send spent writing them,
// waiting for room in the socket's buffer included, and the time Receive
// spent reading a message from its first byte to its last. The time Receive
// waits for a message to begin is idle, not transfer, and is not counted.
// The counts are relaxed atomics, read at any time from any thread, and cost
// a few additions and two reads of the clock per message. The bytes sent are
// counted as each leaves, in the middle of a message too, so that a send
// that blocks shows whether it still moves: one whose count stands still
// has a peer that reads nothing. A transport with a
// link under it also gives the link's state, as its kernel keeps it, which
// a run's hints read once per phase
// (docs/adr/0025-a-run-ends-with-measured-hints.md).

#ifndef UMBRA_CLUSTER_CONNECTION_H_
#define UMBRA_CLUSTER_CONNECTION_H_

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>

#include "umbra/cluster/frame.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

// What a connection is for. A render node has one connection to its
// coordinator
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md), so
// there is one role left; the greetings still carry it, since their layout
// must stay the same in every build for two builds to refuse each other
// (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md). Its value crosses
// the network in the hello, as a little-endian 32-bit number, the width of
// the enum.
//
// NOLINTNEXTLINE(performance-enum-size): its width is the field's on the wire.
enum class ConnectionRole : std::uint32_t {
  // The render node's one connection: small messages and films in chunks;
  // over TCP, it sends each message as soon as it is written, and its socket
  // buffers are sized for the bandwidth of the link times its round trip.
  kControl = 1,
};

// The name of `role` for diagnostics ("control"); the view is of a string
// literal.
[[nodiscard]] std::string_view ConnectionRoleName(ConnectionRole role);

// What a Receive found.
enum class ReceiveStatus : std::uint8_t {
  // A whole message.
  kMessage,
  // No whole message within the time it was given; the part of one that
  // arrived is kept for the next Receive.
  kTimedOut,
  // The connection closed, by either end, between two messages. Nothing
  // more arrives on it.
  kClosed,
};

// What a Receive gives: a message, viewed in place, or why there is none.
struct Received {
  // A message, a timeout or the end of the connection; kind and payload hold
  // something only for kMessage.
  ReceiveStatus status = ReceiveStatus::kTimedOut;
  // The message's kind, when status is kMessage; kNone otherwise.
  MessageKind kind = MessageKind::kNone;
  // The message's payload, when status is kMessage, in the connection's
  // buffer: valid until the connection's next Receive.
  std::span<const std::byte> payload;
};

// What has crossed a connection since it opened, the greetings and every
// frame's header included.
struct ConnectionFigures {
  // Messages Send wrote whole.
  std::uint64_t sent_messages = 0;
  // Bytes Send has written, headers included, each counted as it leaves:
  // those of a message still on its way, or of a Send that failed, among
  // them. Over TCP, a byte leaves once the socket's buffer takes it.
  std::uint64_t sent_bytes = 0;
  // Time spent in Send, from its first byte to its last, a Send that failed
  // included: over TCP, mostly waiting for room in the socket's buffer once
  // the link or the peer falls behind.
  std::chrono::nanoseconds send_time{0};
  // Messages Receive returned whole.
  std::uint64_t received_messages = 0;
  // Bytes Receive read, headers included.
  std::uint64_t received_bytes = 0;
  // Time spent in Receive while a message was arriving, from its first
  // byte to its last: the transfer, without the wait for it to begin.
  std::chrono::nanoseconds receive_time{0};
};

// The state of the link under a connection, as the kernel keeps it for its
// socket (TCP_INFO, tcp(7)) and limits its buffers. TCP sends a stream as
// segments and sends again a segment whose acknowledgement does not come
// back in time; on a healthy link almost none is, so a share of segments
// sent again is a link that drops or corrupts them, or a path whose MTU is
// smaller than its ends believe.
struct LinkFigures {
  // Segments sent since the connection opened, those sent again included.
  std::uint64_t segments_sent = 0;
  // Segments sent again.
  std::uint64_t segments_retransmitted = 0;
  // The kernel's smoothed round trip.
  std::chrono::microseconds round_trip{0};
  // The largest a connection's send buffer may grow on this machine,
  // in bytes, under the kernel's limits (include/umbra/cluster/
  // tcp_transport.h says which); none when they cannot be read.
  std::optional<std::uint64_t> send_buffer_ceiling;
  // The largest a connection's receive buffer may grow, likewise.
  std::optional<std::uint64_t> receive_buffer_ceiling;
};

// A framed connection. One thread may Send while another Receives; Sends
// from several threads are serialized, a message at a time, and so are
// Receives. Close may be called from any thread, at any time.
class Connection {
 public:
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;
  Connection(Connection&&) = delete;
  Connection& operator=(Connection&&) = delete;
  virtual ~Connection() = default;

  // Sends a message of `kind`, its payload `payload`, whole. Fails with
  // kInvalidArgument for a kind that is not one, or a payload beyond its
  // MaxPayload, sending nothing; with kUnavailable when the connection is
  // closed or fails, after which it is closed.
  [[nodiscard]] std::expected<void, core::Error> Send(
      MessageKind kind, std::span<const std::byte> payload);
  // Sends a message whose payload is `parts` one after the other, as one
  // message, without copying them together; fails as Send.
  [[nodiscard]] std::expected<void, core::Error> SendParts(
      MessageKind kind, std::span<const std::span<const std::byte>> parts);
  // Waits at most `timeout` for the next message to be whole. A timeout of
  // 0 only takes what has arrived; a transport in memory never waits. Fails
  // with kUnavailable when the connection fails or closes in the middle of
  // a message, and with kOutOfRange for a frame that is not one; either way
  // the connection is closed.
  [[nodiscard]] std::expected<Received, core::Error> Receive(
      std::chrono::milliseconds timeout) UMBRA_LIFETIMEBOUND;
  // Closes the connection: a Send or Receive blocked on it returns, and
  // every later one finds it closed, at both ends. Never fails; calling it
  // again does nothing.
  void Close();

  // The figures so far; cheap, from any thread.
  [[nodiscard]] ConnectionFigures figures() const;

  // The state of its link now, from any thread: a few system calls, so read
  // once per phase. None for a transport with no link, as one in memory.
  [[nodiscard]] virtual std::optional<LinkFigures> link() const;

 protected:
  Connection() = default;

  // Whether the next WriteSome is the last of its message, so that a transport
  // that gathers bytes knows when to send them.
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
    // Bytes, quiet or ended; bytes is nonzero only for kBytes.
    Stream stream = Stream::kQuiet;
    // How many bytes arrived, at least 1 when stream is kBytes.
    std::size_t bytes = 0;
  };

 private:
  // Writes the first bytes of `bytes`, at least one, waiting for room as
  // long as it takes, and gives how many; `bytes` is never empty. Fails
  // with kUnavailable when the stream is closed or fails.
  [[nodiscard]] virtual std::expected<std::size_t, core::Error> WriteSome(
      std::span<const std::byte> bytes, Flush flush) = 0;
  // Reads what has arrived into `into`, at least one byte, waiting at most
  // `wait` for the first. Fails with kUnavailable when the stream fails.
  [[nodiscard]] virtual std::expected<Chunk, core::Error> ReadSome(
      std::span<std::byte> into, std::chrono::nanoseconds wait) = 0;
  // Closes the stream at both ends, waking a WriteSome or ReadSome blocked on
  // it; called once, from any thread.
  virtual void Shut() = 0;

  // Writes every byte of `bytes`, one WriteSome after another, counting
  // each as it leaves, under send_mutex_.
  [[nodiscard]] std::expected<void, core::Error> WriteAll(
      std::span<const std::byte> bytes, Flush flush)
      UMBRA_REQUIRES(send_mutex_);
  // Writes a message's header and parts, under send_mutex_.
  [[nodiscard]] std::expected<void, core::Error> WriteMessage(
      MessageKind kind, std::uint64_t length,
      std::span<const std::span<const std::byte>> parts)
      UMBRA_REQUIRES(send_mutex_);
  // Reads into reader_ until its message is whole, the stream ends or
  // `deadline` passes, under receive_mutex_.
  [[nodiscard]] std::expected<Received, core::Error> ReadMessage(
      std::chrono::steady_clock::time_point deadline)
      UMBRA_REQUIRES(receive_mutex_);

  // The outcome of a Receive whose ReadSome found `stream`, kQuiet or
  // kEnded, before the message was whole: a timeout, the end of the
  // connection between two messages, or an error within one.
  [[nodiscard]] std::expected<Received, core::Error> Stopped(
      Stream stream) const UMBRA_REQUIRES(receive_mutex_);

  // Serializes Sends, so that messages never interleave.
  std::mutex send_mutex_;
  // Serializes Receives, which share reader_.
  std::mutex receive_mutex_;
  // The message being received, and the last one returned until the next
  // Receive.
  FrameReader reader_ UMBRA_GUARDED_BY(receive_mutex_);
  // Set by the first Close.
  std::atomic<bool> closed_{false};
  // See ConnectionFigures; nanoseconds for the times.
  std::atomic<std::uint64_t> sent_messages_{0};
  // See ConnectionFigures.
  std::atomic<std::uint64_t> sent_bytes_{0};
  // See ConnectionFigures.
  std::atomic<std::int64_t> send_nanoseconds_{0};
  // See ConnectionFigures.
  std::atomic<std::uint64_t> received_messages_{0};
  // See ConnectionFigures.
  std::atomic<std::uint64_t> received_bytes_{0};
  // See ConnectionFigures.
  std::atomic<std::int64_t> receive_nanoseconds_{0};
};

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CLUSTER_CONNECTION_H_
