// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a frame's header is written, and how a FrameReader rebuilds messages
// from a stream. include/umbra/network/transport/frame.h owns the format.
//
// 1. Space() hands out the rest of the header until its 12 bytes are in.
// 2. Advance decodes the length and the kind as the header completes. It
//    checks them against the kind's MaxPayload, so a bad header goes no
//    further. Advance allocates nothing either way.
// 3. Space() then hands out the rest of the payload's buffer, until the
//    payload is whole. A message with no payload is complete with its
//    header.
// 4. When the bytes fill the buffer, Space() grows it. The new size is the
//    largest of 64 KiB, twice the size and the capacity, but never beyond
//    the length. So the bytes a peer claims are allocated only as they
//    come, a doubling at a time. A buffer as large as an earlier message's
//    is reused whole.
// 5. Next forgets the message and keeps the payload's capacity.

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
