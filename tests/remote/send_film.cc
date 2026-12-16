// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Sends a partial film whole. It asks a FilmSender for one message after
// another, until the sender has sent its last. send_film.h says what the
// function is for.

#include "send_film.h"

#include <expected>

#include "umbra/cluster/connection.h"
#include "umbra/core/error.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/protocol.h"

namespace umbra::remote {

std::expected<void, core::Error> SendFilm(cluster::Connection& connection,
                                          ProductFrame product,
                                          const device::PassRanges& ranges,
                                          const device::FilmBuffers& film) {
  FilmSender sender(product, ranges, film.counts, film.vars);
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

}  // namespace umbra::remote
