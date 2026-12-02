// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a Connection frames messages over the stream its subclass moves, and
// counts them; see include/umbra/cluster/connection.h.
//
// Send:
// 1. Check the kind and the payload's length against MaxPayload.
// 2. Under the send lock, write the header and each part, flushing only
//    after the last, so a small message leaves in one segment.
// 3. Write each part one WriteSome after another, counting its bytes as
//    each call writes them, so that a send blocked on a peer that reads
//    nothing shows as a count that stands still.
// 4. Count the time from the first write to the end of the last, and, once
//    the message is sent whole, the message. A failed write
//    leaves part of a message on the stream, which no reader could follow,
//    so it closes the connection.
//
// Receive:
// 1. Under the receive lock, forget the message the last Receive returned.
// 2. Read what arrives into the FrameReader's space until the message is
//    whole, the stream ends or the deadline passes. A message keeps what
//    arrived of it across Receives that time out.
// 3. Count the time from the first byte of the message read in this call,
//    or from the call's start when the message had begun before it, to the
//    call's end.

#include "umbra/cluster/connection.h"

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
#include <string_view>

#include "umbra/cluster/frame.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

namespace umbra::cluster {
namespace {

using core::Error;
using core::ErrorCode;
using Clock = std::chrono::steady_clock;

// Adds `value` to the figure `counter`; relaxed, since a figure orders
// nothing.
template <typename T>
void Count(std::atomic<T>& counter, T value) {
  counter.fetch_add(value, std::memory_order_relaxed);
}

// The nanoseconds from `start` to now, for a time figure.
std::int64_t NanosecondsSince(Clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() -
                                                              start)
      .count();
}

// Adds to a time figure the time a message has been arriving within one
// Receive, whatever the Receive's outcome, when it is destroyed.
class TransferClock {
 public:
  // A clock for `figure`; it runs once Start is called.
  explicit TransferClock(
      std::atomic<std::int64_t>& figure UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : figure_(figure) {}
  TransferClock(const TransferClock&) = delete;
  TransferClock& operator=(const TransferClock&) = delete;
  TransferClock(TransferClock&&) = delete;
  TransferClock& operator=(TransferClock&&) = delete;
  // Adds the time since Start, if it was called, to the figure.
  ~TransferClock() {
    if (start_.has_value()) {
      Count(figure_, NanosecondsSince(*start_));
    }
  }

  // Starts the clock, unless it runs already: the first byte of the message
  // has arrived.
  void Start() {
    if (!start_.has_value()) {
      start_ = Clock::now();
    }
  }

 private:
  // The figure the time goes to, the connection's, which outlives the clock.
  std::atomic<std::int64_t>& figure_;
  // When the clock started; none until it does.
  std::optional<Clock::time_point> start_;
};

// A Receive's outcome of `status` with no message.
Received Without(ReceiveStatus status) {
  return {.status = status, .kind = MessageKind::kNone, .payload = {}};
}

}  // namespace

std::string_view ConnectionRoleName(ConnectionRole role) {
  switch (role) {
    case ConnectionRole::kControl:
      return "control";
    case ConnectionRole::kData:
      return "data";
  }
  return "unknown";
}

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
  auto written = WriteMessage(kind, length, parts);
  Count(send_nanoseconds_, NanosecondsSince(start));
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
    bytes = bytes.subspan(*written);
  }
  return {};
}

std::expected<void, Error> Connection::WriteMessage(
    MessageKind kind, std::uint64_t length,
    std::span<const std::span<const std::byte>> parts) {
  if (closed_.load(std::memory_order_acquire)) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable, "the connection is closed"));
  }
  const FrameHeader header = EncodeFrameHeader(kind, length);
  if (auto written = WriteAll(header, length == 0 ? Flush::kNow : Flush::kMore);
      !written.has_value()) {
    return written;
  }
  std::uint64_t left = length;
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
    Count(received_bytes_, std::uint64_t{chunk->bytes});
    if (auto advanced = reader_.Advance(chunk->bytes); !advanced.has_value()) {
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
    return std::unexpected(Error(ErrorCode::kUnavailable,
                                 "the connection closed within a message"));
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
      .sent_messages = sent_messages_.load(std::memory_order_relaxed),
      .sent_bytes = sent_bytes_.load(std::memory_order_relaxed),
      .send_time = std::chrono::nanoseconds(
          send_nanoseconds_.load(std::memory_order_relaxed)),
      .received_messages = received_messages_.load(std::memory_order_relaxed),
      .received_bytes = received_bytes_.load(std::memory_order_relaxed),
      .receive_time = std::chrono::nanoseconds(
          receive_nanoseconds_.load(std::memory_order_relaxed)),
  };
}

std::optional<LinkFigures> Connection::link() const { return std::nullopt; }

}  // namespace umbra::cluster
