// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Sends a partial film as its header, then its chunks, one message at a time
// (include/umbra/network/protocol/protocol.h explains chunks).

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// A partial film going out, one message at a time: its header, then its chunks.
// Whoever calls it may send other messages between two of the film's. The
// planes are not copied, so they must outlive the FilmSender.
class FilmSender {
 public:
  // The film of `product`, of the passes of `ranges`, whose count plane is
  // `counts` and whose vars' planes are `vars` (contract::film::FilmBuffers).
  FilmSender(ProductFrame product, contract::film::ZonePasses ranges,
             std::span<const float> counts UMBRA_LIFETIME_CAPTURE_BY_THIS,
             std::span<const contract::product::FilmVar> vars
                 UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // Sends the film's next message on `connection`. Returns true once that
  // message was the last. Fails as Connection::Send does. The messages sent
  // before the failure are lost with the connection.
  [[nodiscard]] std::expected<bool, base::core::Error> SendNext(
      transport::Connection& connection);

 private:
  // Sends the header, or the next chunk, on `connection`.
  [[nodiscard]] std::expected<void, base::core::Error> SendHeader(
      transport::Connection& connection) const;
  [[nodiscard]] std::expected<void, base::core::Error> SendChunk(
      transport::Connection& connection);
  // Moves next_ past the planes sent whole.
  void SkipSent();

  // One plane going out.
  struct PlaneBytes {
    // The plane's bytes not yet sent: whole pixels.
    std::span<const std::byte> rest;
    // The bytes of one pixel of the plane, 4 per channel. No chunk ends
    // within a pixel.
    std::size_t pixel = sizeof(float);
  };

  // What the header says of the film.
  ProductFrame product_;
  contract::film::ZonePasses ranges_;
  // Each plane, in order. next_ is the first plane with bytes not yet sent.
  std::vector<PlaneBytes> rest_;
  std::size_t next_ = 0;
  // What goes out next.
  enum class Part : std::uint8_t { kHeader, kChunk };
  Part part_ = Part::kHeader;
};

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
