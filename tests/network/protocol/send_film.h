// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Sends a partial film whole, for a test that plays a render node. A film
// crosses as a header and then chunks, and FilmSender sends one of them per
// call (include/umbra/network/protocol/protocol.h). SendFilm sends them all,
// one after another. A render node's outbox does the same when it has no other
// message to send in between (include/umbra/network/service/outbox.h).
//
// This file is test support. The tests of protocol, service and run link it as
// the library umbra_network_protocol_test_support
// (tests/network/protocol/CMakeLists.txt).

#pragma once

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/network/protocol/film_sender.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"
#include "umbra/shared/film/host_film.h"
#include "umbra/shared/film/zone_passes.h"
#include "umbra/shared/film/zone_pixels.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// Sends the partial film of `product` whole, on `connection`. `film` holds
// the film over the window of `tiles`, the product's image tiles, and
// `ranges` names its passes in each zone. The pixels of those zones go, and
// no other. Fails as Connection::Send does.
[[nodiscard]] std::expected<void, base::core::Error> SendFilm(
    transport::Connection& connection, ProductFrame product,
    const shared::film::ZonePasses& ranges,
    const shared::film::FilmImageTiles& tiles,
    const shared::film::FilmBuffers& film);

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
