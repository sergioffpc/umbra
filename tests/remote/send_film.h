// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A partial film sent whole by a test that plays a render node, its
// messages one after another with nothing between them, through
// remote::FilmSender (include/umbra/remote/protocol.h), as a render node's
// outbox sends them when nothing else is queued (src/remote/outbox.h).
//
// It is test support: the tests of remote and coordinator link it as the
// library umbra_remote_test_support (tests/remote/CMakeLists.txt).

#ifndef UMBRA_TESTS_REMOTE_SEND_FILM_H_
#define UMBRA_TESTS_REMOTE_SEND_FILM_H_

#include <expected>

#include "umbra/cluster/connection.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// Sends the partial film of `product`, of the passes of `ranges`, held in
// `film`, on `connection`, whole. Fails as Connection::Send does.
[[nodiscard]] std::expected<void, core::Error> SendFilm(
    cluster::Connection& connection, ProductFrame product,
    const device::PassRanges& ranges, const device::FilmBuffers& film);

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_TESTS_REMOTE_SEND_FILM_H_
