// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The merge of a distributed render's films: each worker merges its
// devices' films into one, and the coordinator merges the workers' films
// with its own devices', in the order of their session ids
// (docs/adr/0022-remote-devices-are-reached-over-tcp.md,
// docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
//
// A film holds the running mean of the samples a device rendered, with its
// count of passes, and films merge as batches of a running mean, each
// weighted by its passes (see include/umbra/device/film.h and
// include/umbra/device/host_film.h). A worker's film is the merge of its
// devices', so it holds the mean of every sample it rendered, weighted by
// its passes like a device's: to the coordinator, a worker is one film.
//
// The merge's result is the mean of every sample whatever its order, but
// float32 rounds each step, so two orders give values that differ in their
// last bits. Workers send their films as they finish, in no fixed order;
// the coordinator merges them in the order of their session ids, the
// coordinator's own devices first (session 0, in the order of its
// devices), then the workers counting up from 1. So the same films, with
// the same counts, merge into the same bits whatever order they arrived in.

#ifndef UMBRA_REMOTE_FILMS_H_
#define UMBRA_REMOTE_FILMS_H_

#include <cstdint>
#include <span>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// A worker's film of a render product, as the coordinator holds it.
struct SessionFilm {
  // The worker's session id, from 1 up; 0 is the coordinator's.
  std::uint32_t session = 0;
  // Its means, laid out as the product's FilmLayout, and the passes they
  // average; a film of no pass is left out of a merge.
  device::FilmView film;
};

// The vars of a film over `film`, laid out as `layout`: one per plane, in
// its order, whose pixels are the plane's floats, for a merge to write
// into. `film` holds at least layout.floats floats.
[[nodiscard]] std::vector<device::FilmVar> VarsOver(
    const device::FilmLayout& layout,
    std::span<float> film UMBRA_LIFETIMEBOUND);

// Merges `films`, whatever their order, into `into`, laid out as `layout`,
// in ascending order of their session ids, each id once: `into` then holds
// the mean of every film's means weighted by their passes, the first film
// copied as it is. Returns the passes merged; when none, `into` is left as
// it was. Host code, outside the hot path.
std::uint64_t MergeInSessionOrder(std::span<const SessionFilm> films,
                                  const device::FilmLayout& layout,
                                  std::span<float> into);

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_FILMS_H_
