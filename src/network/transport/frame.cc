// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the header of a frame is written, and how a FrameReader puts messages
// together again from a stream of bytes.
// include/umbra/network/transport/frame.h explains frames.
//
// The reader works in turns with its caller. Space() says where the next bytes
// go, the caller puts some there, and Advance says how many it put:
//
// 1. Until the 12 bytes of the header are in, Space() gives the rest of the
//    header.
// 2. When the header is whole, Advance reads the length and the kind from it,
//    and checks them against the kind's MaxPayload. A bad header fails here,
//    before anything is allocated.
// 3. Space() then gives the rest of the payload's buffer, until the payload is
//    whole. A message with no payload is whole with its header.
// 4. When the buffer is full and the payload is not whole, Space() grows the
//    buffer. The new size is the largest of three: 64 KiB, twice the size, and
//    the capacity that the buffer has from an earlier message. It is never more
//    than the payload's length. A payload of 200 KiB, for example, goes into a
//    new buffer of 64 KiB, then 128 KiB, then 200 KiB. So a peer that claims a
//    long payload gets the memory only as it sends the bytes.
// 5. Next forgets the message, and keeps the memory of the payload's buffer.

#include "umbra/network/transport/frame.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>

#include "bytes.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/network/transport/message.h"

namespace umbra::network::transport {
namespace {

using base::core::Error;
using base::core::ErrorCode;

// The offset of the kind in a header, after the 8 bytes of the length.
constexpr std::size_t kKindOffset = 8;

// The size the payload's buffer grows to first, 64 KiB. A message of no
// more bytes is read in one piece.
constexpr std::uint64_t kFirstPayloadBytes =
    (64U * base::quantity::kKiB).Value();

}  // namespace

FrameHeader EncodeFrameHeader(MessageKind kind, std::uint64_t length) {
  FrameHeader header{};
  const auto out = std::span(header);
  PutBytes(length, out.first<sizeof(length)>());
  PutBytes(kind, out.subspan<kKindOffset, sizeof(kind)>());
  return header;
}

std::span<std::byte> FrameReader::Space() {
  if (header_filled_ < kFrameHeaderBytes) {
    return std::span(header_).subspan(header_filled_);
  }
  if (payload_filled_ == payload_.size() && payload_.size() < length_) {
    const std::uint64_t grown = std::max({
        kFirstPayloadBytes,
        std::uint64_t{2} * payload_.size(),
        std::uint64_t{payload_.capacity()},
    });
    payload_.resize(static_cast<std::size_t>(std::min(grown, length_)));
  }
  return std::span(payload_).subspan(payload_filled_);
}

std::expected<void, Error> FrameReader::Advance(std::size_t count) {
  if (header_filled_ < kFrameHeaderBytes) {
    header_filled_ += count;
    if (header_filled_ < kFrameHeaderBytes) {
      return {};
    }
    const auto bytes = std::span<const std::byte, kFrameHeaderBytes>(header_);
    const auto length =
        GetBytes<std::uint64_t>(bytes.first<sizeof(std::uint64_t)>());
    kind_ = GetBytes<MessageKind>(
        bytes.subspan<kKindOffset, sizeof(MessageKind)>());
    const std::optional<std::uint64_t> limit = MaxPayload(kind_);
    if (!limit.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kOutOfRange,
                std::format("a message of unknown kind {}",
                            static_cast<std::uint32_t>(kind_))));
    }
    if (length > *limit) {
      return std::unexpected(
          Error(ErrorCode::kOutOfRange,
                std::format("a {} message of {} bytes, beyond its {}",
                            MessageKindName(kind_), length, *limit)));
    }
    length_ = length;
    return {};
  }
  payload_filled_ += count;
  return {};
}

void FrameReader::Next() {
  header_filled_ = 0;
  kind_ = MessageKind::kNone;
  length_ = 0;
  payload_.clear();
  payload_filled_ = 0;
}

bool FrameReader::IsComplete() const {
  return header_filled_ == kFrameHeaderBytes && payload_filled_ == length_;
}

bool FrameReader::HasBegun() const { return header_filled_ > 0; }

}  // namespace umbra::network::transport
