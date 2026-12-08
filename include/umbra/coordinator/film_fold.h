// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The film the coordinator of a distributed render holds of one render
// product, and how the render nodes' partial films fold into it: the owner
// of the double-buffered fold.
//
// A partial film holds, per pixel, the count of the samples its means
// average, then, per var, the running mean of those samples
// (include/umbra/device/film.h), so folding a pixel of it, of mean x over
// m samples, into a film whose pixel holds the mean μ of n samples gives
// μ + (x − μ)·m / (n + m), the mean of all n + m, and a count of n + m:
// the mean of the films weighted by their counts, pixel by pixel, exact up
// to float rounding, in whatever order they arrive. Each pixel of a film
// folds on its own, as its plane's fold kind says
// (device::FoldPixels), so a film folds as its chunks arrive, with no
// buffer that holds it whole: its count plane comes first, so a pixel's m
// is known before any of its means, and each chunk ends on a pixel, so
// that no pixel's floats are split between two folds.
//
// Two films, double-buffered. Each chunk folds from the current film into
// the second, at the same floats: μ and n from the current, x from the
// chunk, the result in the second. The chunks of the count plane write n +
// m into the second film, so that a pixel's m is the second's count less
// the current's when its means fold, and no third buffer holds it. Once
// the film's last chunk has folded, the second holds the new film
// everywhere and the two swap. Until then the current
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
#include "umbra/device/film.h"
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

  // Starts a product frame whose film is laid out as `layout`: no pass
  // folded, every pixel's count 0, no film arriving, and no render node
  // waiting. Fails with kInvalidArgument for more floats than were
  // reserved.
  [[nodiscard]] std::expected<void, core::Error> Start(
      const device::FilmLayout& layout);

  // Has the product frame just started hold `film`, the film of its
  // checkpoint, its counts and means, of the passes of `folded`, as if one
  // film of them had folded: a run resumed takes up its product frame
  // there. Fails with kInvalidArgument, holding nothing, unless `film` is
  // of the frame's floats and nothing is folded or arriving yet.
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

  // Folds the next chunk of `sender`'s film, `bytes` of float32 counts and
  // means, into the second film, each pixel as its plane's fold kind says;
  // gives true once the film is whole, the films swapped, and the grant
  // released. Fails with kInvalidArgument when `sender` has no film
  // arriving, or the chunk goes beyond its floats or ends within a pixel
  // of a plane, a float included.
  [[nodiscard]] std::expected<bool, core::Error> Fold(
      std::uint32_t sender, std::span<const std::byte> bytes);

  // `sender`'s connection dropped: it waits no more, its grant is released,
  // and the film arriving from it, if any, is discarded with the second
  // film. Gives the passes of that film, which the current one does not
  // hold: none when it had none arriving.
  [[nodiscard]] device::PassRanges Drop(std::uint32_t sender);

  // The current film: the frame's floats, each pixel's count of the
  // samples folded and their means, laid out as the frame's layout, valid
  // until the next Fold or Start.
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

  // Copies `bytes`, a chunk's float32 values at whatever alignment its
  // message left them, into chunk_.
  void CopyChunk(std::span<const std::byte> bytes);
  // Folds chunk_, the film's floats from `start` on, into the second film,
  // one segment per plane it crosses, each whole pixels of its plane.
  void FoldChunk(std::uint64_t start);
  // Writes into the second film the counts n + m of the pixels from the
  // count plane's float `offset` on, m the floats of `chunk`.
  void FoldCounts(std::uint64_t offset, std::span<const float> chunk);
  // Folds into the second film the floats of `chunk` from the film's float
  // `offset` on, whole pixels of the var's `plane`, as its fold kind says,
  // each pixel's m its count in the second film less its n in the current.
  void FoldMeans(const device::FilmPlane& plane, std::uint64_t offset,
                 std::span<const float> chunk);

  // The two films, each of the reserved floats; current_ is the index of
  // the current one.
  std::array<std::vector<float>, 2> buffers_;
  std::size_t current_ = 0;
  // How the frame's film lays out its count plane and its vars' planes;
  // its floats are the frame's.
  device::FilmLayout layout_;
  // A chunk's floats, copied out of its bytes, and the counts of the
  // pixels whose means it folds, m: reused from chunk to chunk.
  std::vector<float> chunk_;
  std::vector<float> added_;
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
