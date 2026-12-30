// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Sends a partial film as its header, then its chunks, one message at a time
// (include/umbra/network/protocol/protocol.h explains chunks).
//
// A render node holds its partial film as a film of the whole image: a count
// plane and one render buffer per var, over the data window. Only the pixels
// of the film's zones hold samples. So the sender reads the film of those
// zones out of the planes, run by run
// (include/umbra/contract/film/zone_pixels.h), and the chunks carry that:
//
//   a plane of the whole image          the chunks
//    ·  ·  2  3                           2  3  6  7
//    ·  ·  6  7                           (the image tile of the film's zone)

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// A partial film going out, one message at a time: its header, then its chunks.
// Whoever calls it may send other messages between two of the film's. The
// planes and the image tiles are not copied, so they must outlive the
// FilmSender.
class FilmSender {
 public:
  // The film of `product`, of the passes of `passes`. Its pixels are those of
  // the zones of `passes` among `tiles`, the product's image tiles. They are
  // read from the planes of the whole image: the count plane `counts`, and
  // the vars' planes `vars` (contract::film::FilmBuffers). Each plane holds
  // every pixel of the window of `tiles`.
  FilmSender(ProductFrame product, contract::film::ZonePasses passes,
             const contract::film::FilmImageTiles& tiles
                 UMBRA_LIFETIME_CAPTURE_BY_THIS,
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
  // Goes on to the next plane, at the first pixel of the film's zones.
  void NextPlane();

  // One plane of the whole image.
  struct Plane {
    // The plane's floats, for every pixel of the window.
    std::span<const float> floats;
    // The floats of one pixel of the plane, at least 1. No chunk ends within
    // a pixel.
    base::quantity::ChannelCount channels{1};
  };

  // What the header says of the film.
  ProductFrame product_;
  contract::film::ZonePasses passes_;
  // The product's image tiles, which say where the pixels of the zones lie
  // in a plane.
  const contract::film::FilmImageTiles* tiles_;
  // The pixels of the film's zones: those that the film holds of each plane.
  base::quantity::PixelCount pixels_;
  // Each plane, in order. next_ is the plane being sent, and walk_ where the
  // next run of it lies. left_ counts the pixels of the plane not yet sent.
  std::vector<Plane> planes_;
  std::size_t next_ = 0;
  contract::film::ZoneWalk walk_;
  base::quantity::PixelCount left_;
  // What goes out next.
  enum class Part : std::uint8_t { kHeader, kChunk };
  Part part_ = Part::kHeader;
};

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
