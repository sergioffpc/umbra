// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Sends a partial film whole. It asks a FilmSender for one message after
// another, until the sender has sent its last. send_film.h says what the
// function is for.

#include "send_film.h"

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/network/protocol/film_sender.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"

namespace umbra::network::protocol {

std::expected<void, base::core::Error> SendFilm(
    transport::Connection& connection, ProductFrame product,
    const contract::film::ZonePasses& ranges,
    const contract::film::FilmImageTiles& tiles,
    const contract::film::FilmBuffers& film) {
  FilmSender sender(product, ranges, tiles, film.counts, film.vars);
  while (true) {
    const auto sent = sender.SendNext(connection);
    if (!sent.has_value()) {
      return std::unexpected(sent.error());
    }
    if (*sent) {
      return {};
    }
  }
}

}  // namespace umbra::network::protocol
