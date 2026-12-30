// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The product film: the film in which the coordinator node gathers a whole
// image. The coordinator node is the machine that leads a render. It denoises
// the product film and writes it as an image file. This file owns the product
// film and the double-buffered fold.
//
// The problem. The render nodes, the machines that render, send what they
// rendered as partial films (include/umbra/contract/pass/product_passes.h). The
// coordinator node has to join them all. A film is large, so it crosses the
// network in small pieces, called chunks. A connection may drop in the middle
// of a film. If the first half were already mixed into the image, it could not
// be taken out again. Some pixels would then hold samples that others lack, and
// when another render node renders the lost passes again, those samples would
// count twice.
//
// The fold. To fold a partial film into the product film is to join the two,
// pixel by pixel. The mean moves toward the partial film's mean, by the share
// that the partial film has of all the samples
// (include/umbra/contract/film/film_layout.h). For example, a pixel holds a
// mean of 0.5 over 3 samples, and the partial film brings 0.9 over 1 sample.
// The new mean is 0.5 + 0.4 × 1/4 = 0.6, over 4 samples. With μ and n the mean
// and the count held, and x and m those of the partial film:
//
//   μ ← μ + (x − μ)·m / (n + m)
//
// The result is the mean of all the samples. The order in which the films
// arrive changes it by no more than float rounding.
//
// The solution: two buffers. The product film has two buffers, each as large as
// the whole film. The current buffer holds every film folded so far. A partial
// film arrives as the film of its zones: it holds the pixels of the image tiles
// that its render node rendered, and no other
// (include/umbra/contract/film/zone_pixels.h). Each chunk is folded with the
// same pixels of the current buffer, and the result goes into the second
// buffer, at those pixels:
//
//   current buffer ──┐
//                    ├── fold ──▶ second buffer      for each chunk
//   chunk ───────────┘
//
//   current buffer ◀── copy ─── second buffer        after the last chunk
//
// After the last chunk, the second buffer holds the new film in the image
// tiles of the partial film. Those image tiles are copied into the current
// buffer, and the rest of it stays as it is. Until then, nothing has changed
// the current buffer. So if the connection drops halfway through a film:
//
// 1. The coordinator node forgets the film. What the second buffer holds of
//    it stays there, and the next film of those image tiles writes over it.
// 2. The current buffer still holds every film folded before.
// 3. The passes of the lost film go back, to be rendered again.
//
// So no pass counts twice, and none is missing. And since each chunk folds as
// it arrives, no third buffer has to hold a whole partial film.
//
// What a film costs. The fold reads and writes the pixels of the film's image
// tiles, and the copy writes them once more. A film of a sixteenth of the
// image costs a sixteenth of what a film of the whole image costs, however
// large the image is.
//
// Two rules about chunks. They let each chunk fold as it arrives:
//
// - The count plane comes first. So the count m of a pixel is known before its
//   means arrive. The count plane's chunks write n + m into the second buffer.
//   When the means arrive, m is the second buffer's count less the current
//   buffer's. In the example above, 4 − 3 = 1.
// - Each chunk ends at the end of a pixel. Some planes fold all the numbers of
//   a pixel together (the fold kinds of film_layout.h), so no chunk may split
//   them.
//
// Memory. The coordinator node reserves both buffers as the run starts, for the
// product's largest frame. So a run that needs more memory than there is gets
// refused before any machine renders.
//
// Grants. If two render nodes sent films of one product at the same time, two
// folds would need the second buffer. So a render node first says that it has a
// film ready (kFilmReady). It sends the film only once the coordinator node
// grants it (kFilmSend, include/umbra/network/protocol/protocol.h). One film of
// a product arrives at a time, and the other render nodes wait in the order in
// which they asked. They render on meanwhile, and what they render joins the
// film that they send later.
//
// Going on from a checkpoint. A render that was stopped starts from the film
// that its checkpoint kept. That film becomes the current buffer, and the films
// of the missing passes fold into it like any other.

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
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::film {

// Is the tag of the partial films a product film folds.
struct PartialFilm {
  using Rep = std::uint64_t;
};

// How many partial films folded.
using PartialFilmCount = base::quantity::Count<PartialFilm>;

// The product film of one render product. It holds the two buffers, the
// partial film that is arriving, and which render node may send the next. A
// render node is named by its number in the run. The class is not
// thread-safe: its caller makes one call at a time.
class ProductFilm {
 public:
  // Reserves two buffers of `floats` floats each, the size of the product's
  // largest frame. Fails with kOutOfRange when they do not fit the machine's
  // memory.
  [[nodiscard]] static std::expected<ProductFilm, base::core::Error> Reserve(
      FilmFloatCount floats);

  // The bytes both buffers hold.
  [[nodiscard]] base::quantity::Bytes reserved_bytes() const;

  // Starts a product frame whose film is laid out as `layout`, over the data
  // window of `tiles`, the frame's image tiles. No pass is folded, every count
  // and mean is 0, no film is arriving, and no render node waits. Fails with
  // kInvalidArgument when the layout needs more floats than are reserved, or
  // when `tiles` hold other pixels than the layout's.
  [[nodiscard]] std::expected<void, base::core::Error> Start(
      const FilmLayout& layout, FilmImageTiles tiles);

  // Loads `film`, the counts and means of the checkpoint's film, into the
  // product frame just started. `film` holds the passes of `folded`, in each
  // zone. The
  // product film then holds them as if one film of them had folded. A
  // resumed run takes up its product frame from here.
  //
  // Fails with kInvalidArgument, and holds nothing, in two cases: `film` is
  // not the frame's size, or a film is already folded or arriving.
  [[nodiscard]] std::expected<void, base::core::Error> Resume(
      const ZonePasses& folded, std::span<const float> film);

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

  // Whether `sender` holds the grant: it may send a film, or is sending it.
  [[nodiscard]] bool IsGranted(base::identity::RenderNodeId sender) const {
    return granted_ == sender;
  }

  // Whether `sender` has a film ready and waits for GrantNext.
  [[nodiscard]] bool IsWaiting(base::identity::RenderNodeId sender) const;

  // Begins the film of `sender`, the film of the zones of `passes`: it holds
  // the passes of `passes` in each zone, and the pixels of those zones' image
  // tiles. Its chunks carry `floats` floats. Fails with kInvalidArgument
  // unless:
  // - `sender` is granted, and has no film arriving;
  // - `passes` hold a pass, and every zone of them lies within the frame's
  //   image tiles;
  // - `floats` is the size of the film of those zones.
  // The caller checks that the film holds no pass folded already: the
  // coordinator node asks its ledger
  // (include/umbra/contract/pass/pass_ledger.h).
  [[nodiscard]] std::expected<void, base::core::Error> Begin(
      base::identity::RenderNodeId sender, const ZonePasses& passes,
      FilmFloatCount floats);

  // Folds the next chunk of the film of `sender` into the second buffer.
  // `bytes` holds float32 counts and means. Each pixel folds as its plane's
  // fold kind says. Returns true once the film is whole: its image tiles are
  // copied into the current buffer, and the grant is released.
  //
  // Fails with kInvalidArgument in three cases. `sender` has no film
  // arriving. The chunk goes beyond the film's floats. The chunk ends inside
  // a pixel of a plane, or inside a float.
  [[nodiscard]] std::expected<bool, base::core::Error> Fold(
      base::identity::RenderNodeId sender, std::span<const std::byte> bytes);

  // Records that the connection of `sender` dropped. The render node no
  // longer waits, and its grant is released. The film arriving from it, if
  // any, is forgotten. Returns the passes of that film, which the current
  // buffer does not hold. Returns none when no film was arriving.
  [[nodiscard]] ZonePasses Drop(base::identity::RenderNodeId sender);

  // The passes of the film arriving from `sender`, from its Begin until its
  // last chunk folds or it drops. None when no film of `sender` is arriving.
  [[nodiscard]] ZonePasses ArrivingFrom(
      base::identity::RenderNodeId sender) const;

  // The current buffer: the frame's floats, laid out by the frame's layout.
  // They hold each pixel's count of the folded samples, and their means. The
  // span is valid until the next Fold or Start.
  [[nodiscard]] std::span<const float> film() const UMBRA_LIFETIMEBOUND;
  // The passes folded into the current buffer, in each zone. A pixel that no
  // zone holds has a count of 0, unless a checkpoint's film gave it one.
  [[nodiscard]] const ZonePasses& folded() const UMBRA_LIFETIMEBOUND {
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
    // The passes the film holds, in each zone.
    ZonePasses passes;
    // How the film lays out its planes: those of the frame's layout, over
    // the pixels of the film's zones.
    FilmLayout layout;
    // The film's floats folded so far.
    FilmFloatCount folded_floats;
    // How far the chunks have come through the pixels of the plane that
    // they are in.
    ZoneWalk walk;
  };

  // Copies `bytes` into chunk_. `bytes` holds a chunk's float32 values, at
  // whatever alignment the message left them.
  void CopyChunk(std::span<const std::byte> bytes);
  // Folds chunk_, the floats of the film `arriving` from `start` on, into the
  // second buffer. It folds one segment per plane the chunk crosses. Each
  // segment is whole pixels of its plane.
  void FoldChunk(Arriving& arriving, FilmFloatIndex start);
  // Folds `segment`, the next whole pixels of one plane of the film
  // `arriving`, run by run. `plane` is that plane in the frame's layout, or
  // none for the count plane.
  void FoldSegment(Arriving& arriving, const std::optional<FilmPlane>& plane,
                   std::span<const float> segment);
  // Writes the counts n + m into the second buffer, for the pixels of `run`.
  // The floats of `chunk` are the m.
  void FoldCounts(const PixelRun& run, std::span<const float> chunk);
  // Folds the floats of `chunk` into the second buffer. They are the pixels
  // of `run` in the render var's `plane` of the frame's layout, and fold as
  // its fold kind says. A pixel's m is its count in the second buffer less
  // its n in the current buffer.
  void FoldMeans(const FilmPlane& plane, const PixelRun& run,
                 std::span<const float> chunk);
  // Copies the image tiles of the zones of `passes` from the second buffer
  // into the current one: their counts, and their means in every plane.
  void Accept(const ZonePasses& passes);

  // The two buffers, each of the reserved size.
  std::array<std::vector<float>, 2> buffers_;
  // One of the two buffers of buffers_.
  enum class Buffer : std::uint8_t {
    // The first buffer, which is current when it is reserved.
    kFirst,
    // The other one.
    kSecond,
  };
  // The floats of `buffer`.
  [[nodiscard]] std::vector<float>& BufferOf(Buffer buffer) {
    return buffers_.at(std::to_underlying(buffer));
  }
  [[nodiscard]] const std::vector<float>& BufferOf(Buffer buffer) const {
    return buffers_.at(std::to_underlying(buffer));
  }
  // The buffer that is not `buffer`.
  [[nodiscard]] static Buffer Other(Buffer buffer) {
    return buffer == Buffer::kFirst ? Buffer::kSecond : Buffer::kFirst;
  }

  // Which of buffers_ is the current buffer.
  Buffer current_ = Buffer::kFirst;
  // How the frame's film lays out its count plane and its render vars'
  // planes. Its size is the frame's.
  FilmLayout layout_;
  // The frame's image tiles, which say where the pixels of a film of zones
  // lie in the frame's film.
  FilmImageTiles tiles_;
  // A chunk's floats, copied out of its bytes. Reused from chunk to chunk.
  std::vector<float> chunk_;
  // The m of each pixel whose means the chunk folds. Reused from chunk to
  // chunk.
  std::vector<float> added_;
  // See folded().
  ZonePasses folded_;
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
