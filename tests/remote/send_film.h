// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Sends a partial film whole, for a test that plays a render node. The
// film's messages go out one after another, with nothing between them,
// through remote::FilmSender (include/umbra/remote/protocol.h). A render
// node's outbox sends them the same way when nothing else is queued
// (src/remote/outbox.h).
//
// This file is test support. The tests of remote and coordinator node link it
// as the library umbra_remote_test_support (tests/remote/CMakeLists.txt).

#pragma once

#include <expected>

#include "umbra/cluster/connection.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// Sends the partial film of `product` whole, on `connection`. `film`
// holds the film, and `ranges` names its passes. Fails as
// Connection::Send does.
[[nodiscard]] std::expected<void, core::Error> SendFilm(
    cluster::Connection& connection, ProductFrame product,
    const device::PassRanges& ranges, const device::FilmBuffers& film);

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END
