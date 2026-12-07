// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The film the coordinator of a distributed render holds of one render
// product, and how the render nodes' partial films fold into it: the owner
// of the double-buffered fold.
//
// A partial film holds, per float, the running mean of the passes of its
// ranges (include/umbra/device/film.h), so folding it into a film that
// holds the mean μ of n passes, as a batch x of its m passes, gives
// μ + (x − μ)·m / (n + m), the mean of all n + m: the mean of the films
// weighted by their passes, exact up to float rounding, in whatever order
// they arrive. Each float of a film folds on its own, so a film folds as
// its chunks arrive, with no buffer that holds it whole.
//
// Two films, double-buffered. Each chunk folds from the current film into
// the second, at the same floats: μ from the current, x from the chunk, the
// result in the second. Once the film's last chunk has folded, the second
// holds the new mean everywhere and the two swap. Until then the current
// film is untouched: a film whose connection drops halfway is discarded
// with the second film, the current one still holds every pass folded, and
// the interrupted film's passes go back to be rendered again, so that no
// pass is counted twice or lost. Both films are reserved once, at the start
// of the run, sized for the product's largest frame, so that the memory a
// run needs is known, and refused, before any render node renders.
//
//   current ──┐
//             ├─ UpdateMean ──► second      chunk after chunk
//   chunk   ──┘
//   last chunk: current ⇄ second
//
// Authorization. A render node sends a film of the product only when the
// coordinator lets it (kFilmReady, then kFilmSend: see
// include/umbra/remote/protocol.h), one at a time per product: the others
// wait, in the order they asked, keeping their passes in the film they will
// send, so that no film waits whole in memory on either side and films fold
// in the order they arrive.
//
// A run resumed from its checkpoint starts a product frame from the
// checkpoint's film: it is the current film, holding its passes, and the
// films of the passes it lacks fold into it as into any other.

#ifndef UMBRA_COORDINATOR_FILM_FOLD_H_
#define UMBRA_COORDINATOR_FILM_FOLD_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// The two films of one render product, the partial films folding into
// them, and which render node may send the next. A render node is named
// by its number in the run. Not thread-safe: the folds of one product are
// serialized by its caller.
class FilmFold {
 public:
  // Reserves two films of `floats` floats each, the product's largest
  // frame's. Fails with kOutOfRange when the memory cannot be had.
  [[nodiscard]] static std::expected<FilmFold, core::Error> Reserve(
      std::uint64_t floats);

  // The bytes both films hold.
  [[nodiscard]] std::uint64_t reserved_bytes() const;

  // Starts a product frame whose film takes `floats` floats: no pass folded,
  // no film arriving, and no render node waiting. Fails with
  // kInvalidArgument for more floats than were reserved.
  [[nodiscard]] std::expected<void, core::Error> Start(std::uint64_t floats);

  // Has the product frame just started hold `film`, the film of its
  // checkpoint, of the passes of `folded`, as if one film of them had
  // folded: a run resumed takes up its product frame there. Fails with
  // kInvalidArgument, holding nothing, unless `film` is of the frame's
  // floats and nothing is folded or arriving yet.
  [[nodiscard]] std::expected<void, core::Error> Resume(
      const device::PassRanges& folded, std::span<const float> film);

  // What a render node with a film ready is told.
  enum class Answer : std::uint8_t {
    // Send it now (kFilmSend).
    kSend,
    // Wait: another film of the product is granted, or others wait before
    // it.
    kWait,
  };

  // Render node `sender` has a film ready to send: it is granted at once
  // when no film of the product is granted or waiting, and otherwise waits,
  // behind those that asked before it, for GrantNext; a render node whose
  // film is arriving waits too.
  [[nodiscard]] Answer Ready(std::uint32_t sender);

  // The render node that may send its film now, if any.
  [[nodiscard]] std::optional<std::uint32_t> Granted() const {
    return granted_;
  }

  // Once no film is granted, grants the render node that has waited
  // longest, if any, and gives it; none while a film is granted.
  [[nodiscard]] std::optional<std::uint32_t> GrantNext();

  // Begins `sender`'s film of the passes of `ranges`, whose chunks carry
  // `floats` floats. Fails with kInvalidArgument unless `sender` is granted
  // and has no film arriving, `floats` is the frame's, and none of the
  // passes is folded already.
  [[nodiscard]] std::expected<void, core::Error> Begin(
      std::uint32_t sender, const device::PassRanges& ranges,
      std::uint64_t floats);

  // Folds the next chunk of `sender`'s film, `bytes` of float32 means, into
  // the second film; gives true once the film is whole, the films swapped,
  // and the grant released. Fails with kInvalidArgument when `sender` has
  // no film arriving, or the chunk goes beyond its floats or splits a
  // float.
  [[nodiscard]] std::expected<bool, core::Error> Fold(
      std::uint32_t sender, std::span<const std::byte> bytes);

  // `sender`'s connection dropped: it waits no more, its grant is released,
  // and the film arriving from it, if any, is discarded with the second
  // film. Gives the passes of that film, which the current one does not
  // hold: none when it had none arriving.
  [[nodiscard]] device::PassRanges Drop(std::uint32_t sender);

  // The current film: the frame's floats, the mean of the passes folded,
  // valid until the next Fold or Start.
  [[nodiscard]] std::span<const float> film() const UMBRA_LIFETIMEBOUND;
  // The passes folded into it.
  [[nodiscard]] const device::PassRanges& folded() const UMBRA_LIFETIMEBOUND {
    return folded_;
  }
  // The partial films folded into it.
  [[nodiscard]] std::uint64_t films() const { return films_; }

 private:
  explicit FilmFold(std::array<std::vector<float>, 2> films)
      : buffers_(std::move(films)) {}

  // The film arriving: its sender, passes and the floats folded so far.
  struct Arriving {
    std::uint32_t sender = 0;
    device::PassRanges ranges;
    std::uint64_t folded_floats = 0;
  };

  // The two films, each of the reserved floats; current_ is the index of
  // the current one.
  std::array<std::vector<float>, 2> buffers_;
  std::size_t current_ = 0;
  // The floats of the frame's film.
  std::uint64_t floats_ = 0;
  // See folded() and films().
  device::PassRanges folded_;
  std::uint64_t films_ = 0;
  // See Granted().
  std::optional<std::uint32_t> granted_;
  // The render nodes waiting to send, in the order they asked.
  std::deque<std::uint32_t> waiting_;
  // The film arriving from the granted render node, from its header on.
  std::optional<Arriving> arriving_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_FILM_FOLD_H_
