// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Sends a partial film whole, for a test that plays a render node. The
// film's messages go out one after another, with nothing between them,
// through FilmSender (include/umbra/network/protocol/protocol.h). A
// render node's outbox sends them the same way when nothing else is queued
// (src/network/service/outbox.h).
//
// This file is test support. The tests of protocol, service and run link it as
// the library umbra_network_protocol_test_support
// (tests/network/protocol/CMakeLists.txt).

#pragma once

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// Sends the partial film of `product` whole, on `connection`. `film`
// holds the film, and `ranges` names its passes. Fails as
// Connection::Send does.
[[nodiscard]] std::expected<void, base::core::Error> SendFilm(
    transport::Connection& connection, ProductFrame product,
    const contract::film::PassRanges& ranges,
    const contract::film::FilmBuffers& film);

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
