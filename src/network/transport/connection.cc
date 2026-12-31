// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a Connection sends and receives whole messages over the stream of bytes
// that its subclass moves, and how it counts them. What it counts, and why, is
// in include/umbra/network/transport/connection.h.
//
// Send:
// 1. Check the kind, and check the payload's length against the kind's
//    MaxPayload.
// 2. Take the send lock, so that no other message mixes with this one. Write
//    the header, and then each part of the payload. Say with each piece whether
//    more follows. TCP can then send a small message in one packet, and not the
//    header alone first.
// 3. One WriteSome may take only some of the bytes. So call it again until none
//    is left, and count the bytes of each call at once. When a send waits for a
//    peer that reads nothing, its count stands still, and others can see it.
// 4. Count the time from the first write to the end of the last, even when a
//    write fails. Count the message only when it is sent whole.
// 5. If a write fails, close the connection. The stream then ends with part of
//    a message. The peer would take what comes next for the rest of it.
//
// Receive:
// 1. Take the receive lock. Forget the message that the last Receive returned.
// 2. Read what arrives into the space that the FrameReader gives. Stop when the
//    message is whole, the stream ends or the time is up. When the time is up,
//    the part that has arrived stays, and the next Receive goes on from it.
// 3. Count the time from the first bytes of the message to the end of this
//    call. If an earlier call read the first bytes, count from the start of
//    this one.
// 4. On an error, close the connection.
//
// Each count of bytes and each stall is added twice: to the figures of the
// connection, and to the sums of the process.

#include "umbra/network/transport/connection.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <mutex>
#include <optional>
#include <span>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/network/transport/frame.h"
#include "umbra/network/transport/message.h"

namespace umbra::network::transport {
namespace {

using base::core::Error;
using base::core::ErrorCode;
using Clock = std::chrono::steady_clock;

// Adds `value` to the figure `counter`. The add is relaxed, since a figure
// orders no other memory.
template <typename T>
void Count(std::atomic<T>& counter, T value) {
  counter.fetch_add(value, std::memory_order_relaxed);
}

// Adds the time from `start` to now to the time figure `counter`, which
// counts nanoseconds.
void CountSince(std::atomic<std::int64_t>& counter, Clock::time_point start) {
  const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
      Clock::now() - start);
  Count<std::int64_t>(counter, elapsed.count());
}

// Adds to a time figure how long a message arrives within one Receive. The
// clock adds this time when it is destroyed, whatever the Receive's outcome.
class TransferClock {
 public:
  // A clock for `figure`. The clock runs once Start is called.
  explicit TransferClock(
      std::atomic<std::int64_t>& figure UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : figure_(figure) {}
  TransferClock(const TransferClock&) = delete;
  TransferClock& operator=(const TransferClock&) = delete;
  TransferClock(TransferClock&&) = delete;
  TransferClock& operator=(TransferClock&&) = delete;
  // Adds the time since Start to the figure, when Start has run.
  ~TransferClock() {
    if (start_.has_value()) {
      CountSince(figure_, *start_);
    }
  }

  // Starts the clock when the first bytes of the message arrive. Does
  // nothing when the clock runs already.
  void Start() {
    if (!start_.has_value()) {
      start_ = Clock::now();
    }
  }

 private:
  // The connection's figure that takes the time. It outlives the clock.
  std::atomic<std::int64_t>& figure_;
  // When the clock starts. It is none until Start is called.
  std::optional<Clock::time_point> start_;
};

// The outcome of a Receive that returns `status` and no message.
Received Without(ReceiveStatus status) {
  return {.status = status, .kind = MessageKind::kNone, .payload = {}};
}

// The sums over every connection of the process (ReadProcessLinkFigures).
// They are relaxed, as the connection's own figures are.
struct ProcessSums {
  // See ProcessLinkFigures.
  std::atomic<std::uint64_t> sent_bytes{0};
  // See ProcessLinkFigures.
  std::atomic<std::uint64_t> received_bytes{0};
  // See ProcessLinkFigures, in nanoseconds.
  // NOLINTNEXTLINE(custom-umbra-unit-time): std::atomic sums a count.
  std::atomic<std::int64_t> stalled_nanoseconds{0};
};

// The process's one ProcessSums, made on first use.
ProcessSums& Sums() {
  static ProcessSums sums;
  return sums;
}

}  // namespace

std::expected<void, Error> Connection::Send(
    MessageKind kind, std::span<const std::byte> payload) {
  return SendParts(kind, std::span(&payload, 1));
}

std::expected<void, Error> Connection::SendParts(
    MessageKind kind, std::span<const std::span<const std::byte>> parts) {
  std::uint64_t length = 0;
  for (const std::span<const std::byte> part : parts) {
    length += part.size();
  }
  const std::optional<std::uint64_t> limit = MaxPayload(kind);
  if (!limit.has_value() || length > *limit) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("cannot send {} bytes as a message of kind {} ({})", length,
                    static_cast<std::uint32_t>(kind), MessageKindName(kind))));
  }
  const std::scoped_lock lock(send_mutex_);
  const Clock::time_point start = Clock::now();
  auto written = WriteMessage(kind, base::quantity::Bytes(length), parts);
  CountSince(send_nanoseconds_, start);
  if (!written.has_value()) {
    Close();
    return written;
  }
  Count(sent_messages_, std::uint64_t{1});
  return {};
}

std::expected<void, Error> Connection::WriteAll(
    std::span<const std::byte> bytes, Flush flush) {
  while (!bytes.empty()) {
    const auto written = WriteSome(bytes, flush);
    if (!written.has_value()) {
      return std::unexpected(written.error());
    }
    Count(sent_bytes_, std::uint64_t{*written});
    Count(Sums().sent_bytes, std::uint64_t{*written});
    bytes = bytes.subspan(*written);
  }
  return {};
}

std::expected<void, Error> Connection::WriteMessage(
    MessageKind kind, base::quantity::Bytes length,
    std::span<const std::span<const std::byte>> parts) {
  if (closed_.load(std::memory_order_acquire)) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable, "the connection is closed"));
  }
  const FrameHeader header = EncodeFrameHeader(kind, length.Value());
  if (auto written =
          WriteAll(header, length == base::quantity::Bytes() ? Flush::kNow
                                                             : Flush::kMore);
      !written.has_value()) {
    return written;
  }
  std::uint64_t left = length.Value();
  for (const std::span<const std::byte> part : parts) {
    if (part.empty()) {
      continue;
    }
    left -= part.size();
    if (auto written = WriteAll(part, left == 0 ? Flush::kNow : Flush::kMore);
        !written.has_value()) {
      return written;
    }
  }
  return {};
}

std::expected<Received, Error> Connection::Receive(
    std::chrono::milliseconds timeout) {
  const std::scoped_lock lock(receive_mutex_);
  if (reader_.IsComplete()) {
    reader_.Next();
  }
  auto received = ReadMessage(Clock::now() + timeout);
  if (!received.has_value()) {
    Close();
  }
  return received;
}

std::expected<Received, Error> Connection::ReadMessage(
    Clock::time_point deadline) {
  TransferClock clock(receive_nanoseconds_);
  if (reader_.HasBegun()) {
    clock.Start();
  }
  while (!reader_.IsComplete()) {
    const auto wait =
        std::max(Clock::duration::zero(), deadline - Clock::now());
    const auto chunk = ReadSome(reader_.Space(), wait);
    if (!chunk.has_value()) {
      return std::unexpected(chunk.error());
    }
    if (chunk->stream != Stream::kBytes) {
      return Stopped(chunk->stream);
    }
    clock.Start();
    Count(received_bytes_, chunk->bytes.Value());
    Count(Sums().received_bytes, chunk->bytes.Value());
    if (auto advanced =
            reader_.Advance(static_cast<std::size_t>(chunk->bytes.Value()));
        !advanced.has_value()) {
      return std::unexpected(advanced.error());
    }
  }
  Count(received_messages_, std::uint64_t{1});
  return Received{
      .status = ReceiveStatus::kMessage,
      .kind = reader_.kind(),
      .payload = reader_.payload(),
  };
}

std::expected<Received, Error> Connection::Stopped(Stream stream) const {
  if (stream == Stream::kQuiet) {
    return Without(ReceiveStatus::kTimedOut);
  }
  if (reader_.HasBegun()) {
    return std::unexpected(
        Error(ErrorCode::kPeerGone, "the connection closed within a message"));
  }
  return Without(ReceiveStatus::kClosed);
}

void Connection::Close() {
  if (!closed_.exchange(true, std::memory_order_acq_rel)) {
    Shut();
  }
}

ConnectionFigures Connection::figures() const {
  return {
      .sent_messages =
          MessageCount(sent_messages_.load(std::memory_order_relaxed)),
      .sent_bytes =
          base::quantity::Bytes(sent_bytes_.load(std::memory_order_relaxed)),
      .send_time = std::chrono::nanoseconds(
          send_nanoseconds_.load(std::memory_order_relaxed)),
      .received_messages =
          MessageCount(received_messages_.load(std::memory_order_relaxed)),
      .received_bytes = base::quantity::Bytes(
          received_bytes_.load(std::memory_order_relaxed)),
      .receive_time = std::chrono::nanoseconds(
          receive_nanoseconds_.load(std::memory_order_relaxed)),
      .send_stalled = std::chrono::nanoseconds(
          stalled_nanoseconds_.load(std::memory_order_relaxed)),
  };
}

void Connection::CountStall(std::chrono::nanoseconds time) {
  Count(stalled_nanoseconds_, std::int64_t{time.count()});
  Count(Sums().stalled_nanoseconds, std::int64_t{time.count()});
}

ProcessLinkFigures ReadProcessLinkFigures() {
  return {
      .sent_bytes = base::quantity::Bytes(
          Sums().sent_bytes.load(std::memory_order_relaxed)),
      .received_bytes = base::quantity::Bytes(
          Sums().received_bytes.load(std::memory_order_relaxed)),
      .send_stalled = std::chrono::nanoseconds(
          Sums().stalled_nanoseconds.load(std::memory_order_relaxed)),
  };
}

std::optional<LinkFigures> Connection::link() const { return std::nullopt; }

}  // namespace umbra::network::transport
