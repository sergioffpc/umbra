// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the encoders and decoders of several messages share: sending a written
// payload, checking that a payload was read whole, and writing a product frame
// and pass ranges. src/network/protocol/wire.h
// writes and reads the fields themselves.

#pragma once

#include <cstdint>
#include <expected>
#include <format>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "wire.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol::internal {

// Sends `payload` as a message of `kind` on `connection`.
inline std::expected<void, base::core::Error> SendWritten(
    transport::Connection& connection, transport::MessageKind kind,
    WireWriter& payload) {
  return connection.SendParts(kind, payload.parts());
}

// A product frame: its frame's number, then its product's index.
inline void PutProduct(WireWriter& out, ProductFrame product) {
  out.Put(product.frame);
  out.Put(product.product);
}

// Writes `ranges`: their count, then each range's first pass and end.
inline void PutRanges(WireWriter& out,
                      const contract::film::PassRanges& ranges) {
  out.Put<std::uint64_t>(ranges.ranges().size());
  for (const contract::film::PassBatch& range : ranges.ranges()) {
    out.Put(range.first);
    out.Put(range.end);
  }
}

// Writes `passes`: the count of their zones, then each zone's first image
// tile and end, and its ranges as PutRanges writes them.
inline void PutZonePasses(WireWriter& out,
                          const contract::film::ZonePasses& passes) {
  out.Put<std::uint64_t>(passes.zones().size());
  for (const contract::film::ZoneRanges& held : passes.zones()) {
    out.Put(held.zone.first);
    out.Put(held.zone.end);
    PutRanges(out, held.ranges);
  }
}

// `value`, read from `wire`. When `wire` failed or left bytes over, fails
// with kInvalidArgument instead, and names the message's `kind`.
template <typename T>
std::expected<T, base::core::Error> Whole(const WireReader& wire, T value,
                                          transport::MessageKind kind) {
  if (wire.HasFailed() || !wire.rest().empty()) {
    return std::unexpected(
        base::core::Error(base::core::ErrorCode::kInvalidArgument,
                          std::format("a malformed {} message",
                                      transport::MessageKindName(kind))));
  }
  return value;
}

}  // namespace umbra::network::protocol::internal

UMBRA_ASSUME_NONNULL_END
