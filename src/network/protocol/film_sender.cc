// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How FilmSender (include/umbra/network/protocol/film_sender.h) sends a
// partial film. It sends one message per call, so that its caller may send
// others in between:
//
// 1. The first call sends the header, with the product frame, the zone passes
// and
//    the number of floats.
// 2. Each later call sends a chunk of at most kFilmChunkBytes, as views of the
//    film's planes. The planes go in order, the count plane first.
// 3. A chunk may hold the end of one plane and the start of the next. It ends
//    where a pixel ends. So the receiver sees one row of floats, in the order
//    in which the film lays them out.

#include "umbra/network/protocol/film_sender.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>

#include "message_wire.h"
#include "umbra/base/core/error.h"
#include "umbra/contract/film/zone_passes.h"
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
                       std::span<const float> counts,
                       std::span<const contract::product::FilmVar> vars)
    : product_(product), passes_(std::move(passes)) {
  rest_.push_back({.rest = std::as_bytes(counts), .pixel = sizeof(float)});
  for (const contract::product::FilmVar& plane : vars) {
    rest_.push_back({
        .rest = std::as_bytes(std::span<const float>(plane.pixels)),
        .pixel =
            std::max<std::size_t>(plane.channels.Value(), 1) * sizeof(float),
    });
  }
  SkipSent();
}

std::expected<bool, Error> FilmSender::SendNext(
    transport::Connection& connection) {
  auto sent =
      part_ == Part::kHeader ? SendHeader(connection) : SendChunk(connection);
  part_ = Part::kChunk;
  return sent.transform([&] { return next_ >= rest_.size(); });
}

std::expected<void, Error> FilmSender::SendHeader(
    transport::Connection& connection) const {
  std::uint64_t bytes = 0;
  for (const PlaneBytes& plane : rest_) {
    bytes += plane.rest.size();
  }
  WireWriter head;
  PutProduct(head, product_);
  PutZonePasses(head, passes_);
  head.Put(bytes / sizeof(float));
  return SendWritten(connection, MessageKind::kFilmHeader, head);
}

std::expected<void, Error> FilmSender::SendChunk(
    transport::Connection& connection) {
  // A chunk's views may span the end of one plane and the start of the
  // next, but the chunk ends on a pixel. Each view takes the whole pixels of
  // its plane that the room left holds. The chunk ends once the next pixel
  // does not fit. A pixel larger than a whole chunk goes alone. So each
  // chunk carries at least one pixel.
  WireWriter chunk;
  PutProduct(chunk, product_);
  std::uint64_t room = kFilmChunkBytes;
  std::uint64_t put = 0;
  while (next_ < rest_.size()) {
    PlaneBytes& plane = rest_.at(next_);
    const std::uint64_t whole = (room / plane.pixel) * plane.pixel;
    if (whole == 0 && put > 0) {
      break;
    }
    const auto taken = static_cast<std::size_t>(std::min<std::uint64_t>(
        std::max<std::uint64_t>(whole, plane.pixel), plane.rest.size()));
    chunk.PutBytes(plane.rest.first(taken));
    plane.rest = plane.rest.subspan(taken);
    put += taken;
    room -= std::min<std::uint64_t>(room, taken);
    SkipSent();
  }
  return SendWritten(connection, MessageKind::kFilmChunk, chunk);
}

void FilmSender::SkipSent() {
  while (next_ < rest_.size() && rest_.at(next_).rest.empty()) {
    ++next_;
  }
}

}  // namespace umbra::network::protocol
