// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The product film: the film the coordinator node holds of one render product,
// and how the render nodes' partial films fold into it. This file owns the
// double-buffered fold.
//
// The fold. A partial film holds, per pixel, the count of the samples that
// its means average. Then, per render var, it holds the running mean of
// those samples (include/umbra/contract/film/film_layout.h). Folding weights
// each film's mean by its count. Take a pixel of the partial film with mean x
// over m samples. Fold it into a film whose pixel holds the mean μ of n
// samples. The result is the mean of all n + m samples, with count n + m:
//
//   μ ← μ + (x − μ)·m / (n + m)
//
// For example, μ = 0.5 over n = 3 samples and x = 0.9 over m = 1 sample give
// 0.5 + 0.4 × 1/4 = 0.6, over 4 samples. The fold is exact up to float
// rounding, whatever order the films arrive in.
//
// Each pixel of a film folds on its own, as its plane's fold kind says
// (FoldPixels). So a film folds as its chunks arrive, and no buffer
// holds the film whole. Two rules make this work:
//
// - The count plane comes first. So a pixel's m is known before any of its
//   means.
// - Each chunk ends on a pixel. So no fold splits a pixel's floats.
//
// The product film is double-buffered. Each chunk folds from the current buffer
// into the second buffer, at the same floats. μ and n come from the current
// buffer, and x from the chunk. The result goes into the second buffer.
//
// The chunks of the count plane write n + m into the second buffer. So when a
// pixel's means fold, its m is the second buffer's count less the current
// buffer's count. No third buffer holds m.
//
// Once the film's last chunk folds, the second buffer holds the new film
// everywhere, and the two buffers swap. Until then the current buffer stays
// untouched. Say a render node's connection drops halfway through a film:
//
// 1. The coordinator node discards the film, with the second buffer.
// 2. The current buffer still holds every folded pass.
// 3. The interrupted film's passes go back to render again.
//
// So no pass is counted twice, and none is lost.
//
// The coordinator node reserves both buffers once, at the start of the run.
// Each is sized for the product's largest frame. So the run's memory need is
// known before any render node renders, and a run that cannot have it is
// refused.
//
//   current ──┐
//             ├─ UpdateMean ──► second      chunk after chunk
//   chunk   ──┘
//   last chunk: current ⇄ second
//
// Grants. A render node sends a film of the product only when the
// coordinator node grants it: kFilmReady, then kFilmSend
// (include/umbra/network/protocol/protocol.h). Only one film of a product
// arrives at a time. The other render nodes wait, in the order they asked. Each
// keeps its passes in the film it will send. So no film waits whole in memory
// on either side, and films fold in the order they arrive.
//
// A run resumed from its checkpoint starts a product frame from the
// checkpoint's film. That film is the current buffer, and holds its passes.
// The films of the passes it lacks fold into it as into any other.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::film {

// Is the tag of the partial films a product film folds.
struct PartialFilm {
  using Rep = std::uint64_t;
};

// How many partial films folded.
using PartialFilmCount = base::quantity::Count<PartialFilm>;

// The product film of one render product. It holds the two films, the
// partial film folding into them, and which render node may send the next. A
// render node is named by its number in the run. The class is not
// thread-safe. Its caller serializes the folds of one product.
class ProductFilm {
 public:
  // Reserves two films of `floats` floats each, the size of the product's
  // largest frame. Fails with kOutOfRange when the memory is not available.
  [[nodiscard]] static std::expected<ProductFilm, base::core::Error> Reserve(
      FilmFloatCount floats);

  // The bytes both buffers hold.
  [[nodiscard]] base::quantity::Bytes reserved_bytes() const;

  // Starts a product frame whose film is laid out as `layout`. No pass is
  // folded, every pixel's count is 0, no film is arriving, and no render node
  // waits. Fails with kInvalidArgument when the layout needs more floats than
  // are reserved.
  [[nodiscard]] std::expected<void, base::core::Error> Start(
      const FilmLayout& layout);

  // Loads `film`, the counts and means of the checkpoint's film, into the
  // product frame just started. `film` holds the passes of `folded`. The
  // product film then holds them as if one film of them had folded. A
  // resumed run takes up its product frame from here.
  //
  // Fails with kInvalidArgument, and holds nothing, in two cases: `film` is
  // not the frame's size, or a film is already folded or arriving.
  [[nodiscard]] std::expected<void, base::core::Error> Resume(
      const PassRanges& folded, std::span<const float> film);

  // What a render node with a film ready is told.
  enum class Answer : std::uint8_t {
    // Send the film now (kFilmSend).
    kSend,
    // Wait. Another film of the product is granted, or other render nodes
    // wait before this one.
    kWait,
  };

  // Records that render node `sender` has a film ready to send. The film is
  // granted at once when no film of the product is granted or waiting.
  // Otherwise the render node waits for GrantNext, behind those that asked
  // before it. A render node whose film is arriving waits too.
  [[nodiscard]] Answer Ready(base::identity::RenderNodeId sender);

  // Grants the render node that has waited longest, and returns it. Returns
  // none while a film is granted, or when no render node waits.
  [[nodiscard]] std::optional<base::identity::RenderNodeId> GrantNext();

  // Begins the film of `sender`, which holds the passes of `ranges`. Its
  // chunks carry `floats` floats. Fails with kInvalidArgument unless all of
  // these hold:
  //
  // - `sender` is granted, and has no film arriving;
  // - `floats` is the frame's size;
  // - none of the passes is folded already.
  [[nodiscard]] std::expected<void, base::core::Error> Begin(
      base::identity::RenderNodeId sender, const PassRanges& ranges,
      FilmFloatCount floats);

  // Folds the next chunk of the film of `sender` into the second buffer.
  // `bytes` holds float32 counts and means. Each pixel folds as its plane's
  // fold kind says. Returns true once the film is whole: the films are
  // swapped, and the grant is released.
  //
  // Fails with kInvalidArgument in three cases. `sender` has no film
  // arriving. The chunk goes beyond the film's floats. The chunk ends inside
  // a pixel of a plane, or inside a float.
  [[nodiscard]] std::expected<bool, base::core::Error> Fold(
      base::identity::RenderNodeId sender, std::span<const std::byte> bytes);

  // Records that the connection of `sender` dropped. The render node no
  // longer waits, and its grant is released. The coordinator node discards the
  // film arriving from it, if any, with the second buffer. Returns the passes
  // of that film, which the current buffer does not hold. Returns none when no
  // film was arriving.
  [[nodiscard]] PassRanges Drop(base::identity::RenderNodeId sender);

  // The passes of the film arriving from `sender`, from its Begin until its
  // last chunk folds or it drops. None when no film of `sender` is arriving.
  [[nodiscard]] PassRanges ArrivingFrom(
      base::identity::RenderNodeId sender) const;

  // The current buffer: the frame's floats, laid out by the frame's layout.
  // They hold each pixel's count of the folded samples, and their means. The
  // span is valid until the next Fold or Start.
  [[nodiscard]] std::span<const float> film() const UMBRA_LIFETIMEBOUND;
  // The passes folded into the current buffer.
  [[nodiscard]] const PassRanges& folded() const UMBRA_LIFETIMEBOUND {
    return folded_;
  }
  // The number of partial films folded into the current buffer.
  [[nodiscard]] PartialFilmCount films() const { return films_; }

 private:
  explicit ProductFilm(std::array<std::vector<float>, 2> buffers)
      : buffers_(std::move(buffers)) {}

  // The film arriving from the granted render node.
  struct Arriving {
    // The render node that sends the film.
    base::identity::RenderNodeId sender{};
    // The passes the film holds.
    PassRanges ranges;
    // The film's floats folded so far.
    FilmFloatCount folded_floats;
  };

  // Copies `bytes` into chunk_. `bytes` holds a chunk's float32 values, at
  // whatever alignment the message left them.
  void CopyChunk(std::span<const std::byte> bytes);
  // Folds chunk_, the film's floats from `start` on, into the second buffer.
  // It folds one segment per plane the chunk crosses. Each segment is whole
  // pixels of its plane.
  void FoldChunk(FilmFloatIndex start);
  // Writes the counts n + m into the second buffer, for the pixels from the
  // count plane's float `offset` on. The floats of `chunk` are the m.
  void FoldCounts(FilmFloatIndex offset, std::span<const float> chunk);
  // Folds the floats of `chunk` into the second buffer, from the film's float
  // `offset` on. They are whole pixels of the render var's `plane`, and fold
  // as its fold kind says. A pixel's m is its count in the second buffer less
  // its n in the current buffer.
  void FoldMeans(const FilmPlane& plane, FilmFloatIndex offset,
                 std::span<const float> chunk);

  // The two films, each of the reserved size.
  std::array<std::vector<float>, 2> buffers_;
  // One of the two films of buffers_.
  enum class Buffer : std::uint8_t {
    // The first film, which is current at the start.
    kFirst,
    // The second film.
    kSecond,
  };
  // The film of `buffer`.
  [[nodiscard]] std::vector<float>& BufferOf(Buffer buffer) {
    return buffers_.at(std::to_underlying(buffer));
  }
  [[nodiscard]] const std::vector<float>& BufferOf(Buffer buffer) const {
    return buffers_.at(std::to_underlying(buffer));
  }
  // The film that is not `buffer`.
  [[nodiscard]] static Buffer Other(Buffer buffer) {
    return buffer == Buffer::kFirst ? Buffer::kSecond : Buffer::kFirst;
  }

  // The current film of buffers_.
  Buffer current_ = Buffer::kFirst;
  // How the frame's film lays out its count plane and its render vars'
  // planes. Its size is the frame's.
  FilmLayout layout_;
  // A chunk's floats, copied out of its bytes. Reused from chunk to chunk.
  std::vector<float> chunk_;
  // The m of each pixel whose means the chunk folds. Reused from chunk to
  // chunk.
  std::vector<float> added_;
  // See folded().
  PassRanges folded_;
  // See films().
  PartialFilmCount films_;
  // The render node that may send its film now, if any.
  std::optional<base::identity::RenderNodeId> granted_;
  // The render nodes waiting to send, in the order they asked.
  std::deque<base::identity::RenderNodeId> waiting_;
  // The film arriving from the granted render node, from its header on.
  std::optional<Arriving> arriving_;
};

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
