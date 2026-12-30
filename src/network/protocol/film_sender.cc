// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How FilmSender (include/umbra/network/protocol/film_sender.h) sends a
// partial film. It sends one message per call, so that its caller may send
// others in between:
//
// 1. The first call sends the header, with the product frame, the zone passes
//    and the number of floats: those of the film of the zones, not of the
//    whole image.
// 2. Each later call sends a chunk of at most kFilmChunkBytes. The planes go in
//    order, the count plane first. Of each plane, the chunk takes the runs of
//    the film's zones in order (contract::film::FilmImageTiles::Take), and
//    copies each from the plane of the whole image. A run is at most one row of
//    an image tile, so the copies are short.
// 3. A chunk may hold the end of one plane and the start of the next. It ends
//    where a pixel ends. So the receiver sees one row of floats, in the order
//    in which a film of zones lays them out.

#include "umbra/network/protocol/film_sender.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>

#include "message_wire.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "wire.h"

namespace umbra::network::protocol {

using internal::PutProduct;
using internal::PutZonePasses;
using internal::SendWritten;
using internal::WireWriter;
using ::umbra::base::core::Error;
using ::umbra::network::transport::MessageKind;

FilmSender::FilmSender(ProductFrame product, contract::film::ZonePasses passes,
                       const contract::film::FilmImageTiles& tiles,
                       std::span<const float> counts,
                       std::span<const contract::product::FilmVar> vars)
    : product_(product),
      passes_(std::move(passes)),
      tiles_(&tiles),
      pixels_(tiles.PixelsOf(passes_)),
      left_(pixels_) {
  planes_.push_back(
      {.floats = counts, .channels = base::quantity::ChannelCount(1)});
  for (const contract::product::FilmVar& var : vars) {
    planes_.push_back({
        .floats = var.pixels,
        .channels = std::max(var.channels, base::quantity::ChannelCount(1)),
    });
  }
  for (const Plane& plane : planes_) {
    UMBRA_ASSERT(
        plane.floats.size() >= tiles.pixels().Value() * plane.channels.Value(),
        "a plane holds every pixel of the window");
  }
  if (pixels_ == base::quantity::PixelCount()) {
    next_ = planes_.size();
  }
}

std::expected<bool, Error> FilmSender::SendNext(
    transport::Connection& connection) {
  auto sent =
      part_ == Part::kHeader ? SendHeader(connection) : SendChunk(connection);
  part_ = Part::kChunk;
  return sent.transform([&] { return next_ >= planes_.size(); });
}

std::expected<void, Error> FilmSender::SendHeader(
    transport::Connection& connection) const {
  std::uint64_t floats = 0;
  for (const Plane& plane : planes_) {
    floats += pixels_.Value() * plane.channels.Value();
  }
  WireWriter head;
  PutProduct(head, product_);
  PutZonePasses(head, passes_);
  head.Put(floats);
  return SendWritten(connection, MessageKind::kFilmHeader, head);
}

std::expected<void, Error> FilmSender::SendChunk(
    transport::Connection& connection) {
  // A chunk may hold the end of one plane and the start of the next, but it
  // ends on a pixel. It takes run after run, each of the whole pixels that
  // the room left holds. The chunk ends once the next pixel does not fit. A
  // pixel larger than a whole chunk goes alone. So each chunk carries at
  // least one pixel.
  WireWriter chunk;
  PutProduct(chunk, product_);
  std::uint64_t room = kFilmChunkBytes;
  std::uint64_t put = 0;
  while (next_ < planes_.size()) {
    const Plane& plane = planes_.at(next_);
    const std::uint64_t fitting =
        room / (plane.channels.Value() * sizeof(float));
    if (fitting == 0 && put > 0) {
      break;
    }
    const contract::film::PixelRun run = tiles_->Take(
        passes_, walk_,
        base::quantity::PixelCount(std::max<std::uint64_t>(fitting, 1)));
    if (run.IsEmpty()) {
      NextPlane();
      continue;
    }
    const std::span<const std::byte> bytes = std::as_bytes(plane.floats.subspan(
        run.first.Position() * plane.channels.Value(),
        static_cast<std::size_t>(run.count.Value()) * plane.channels.Value()));
    chunk.PutBytes(bytes);
    put += bytes.size();
    room -= std::min<std::uint64_t>(room, bytes.size());
    left_ -= run.count;
    if (left_ == base::quantity::PixelCount()) {
      NextPlane();
    }
  }
  return SendWritten(connection, MessageKind::kFilmChunk, chunk);
}

void FilmSender::NextPlane() {
  ++next_;
  walk_ = contract::film::ZoneWalk();
  left_ = pixels_;
}

}  // namespace umbra::network::protocol
