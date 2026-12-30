// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the chunks of partial films fold into the product film's two buffers.
// include/umbra/contract/film/product_film.h explains the fold and the buffers.
//
// 1. Reserve allocates both buffers and writes zeros into them, so the
//    operating system gives the process all their memory before the run starts.
//    It first checks that the size fits a vector and the machine's memory. The
//    coordinator node is built without exceptions, so an allocation that fails
//    would end it. The check returns an error instead, for a size that cannot
//    fit.
// 2. Start zeroes the count plane of the current buffer. So a frame starts with
//    no sample in any pixel, whatever the frame before left there.
// 3. Begin lays the arriving film out: the planes of the frame's layout, over
//    the pixels of the film's zones (LayoutOver). A film of any other size is
//    refused, so every float that arrives has a pixel of a zone to fold into.
// 4. Fold copies the floats out of a chunk's bytes before it reads them. The
//    bytes lie in a received message, where a float may start at an address
//    that is not aligned for one, and C++ may not read it there. The copy goes
//    into a buffer that all chunks reuse. A chunk must end at the end of a
//    pixel. The chunk before did too, so this one starts at the start of a
//    pixel.
// 5. The chunk folds into the second buffer, from the float where the chunk
//    before ended:
//    a. The chunk is cut into one segment per plane it crosses.
//    b. A segment is cut into runs, the pixels of one row of an image tile
//       (include/umbra/contract/film/zone_pixels.h). A walk says where the
//       next run of the plane lies in the frame's film. It starts again at
//       each plane's first float, and goes on from chunk to chunk.
//    c. A run of the count plane writes each pixel's n + m.
//    d. A run of a var's plane folds as the plane's fold kind says
//       (FoldPixels). n is the current buffer's count, and m the second
//       buffer's count less n. The difference is exact, since counts are whole
//       numbers of at most 2²⁴.
// 6. The film's last float copies the film's runs from the second buffer into
//    the current one, plane by plane, and adds the film's passes to the folded
//    ones. The coordinator node checks, before Begin, that its render node
//    holds them (include/umbra/contract/pass/pass_ledger.h), so none of them
//    is folded already: a pass folded twice would count its samples twice.

#include "umbra/contract/film/product_film.h"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"

namespace umbra::contract::film {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The machine's physical memory. The largest size when the memory cannot
// be read. sysconf gives the pages, and a page's size in bytes.
base::quantity::Bytes MachineMemory() {
  const std::int64_t pages = sysconf(_SC_PHYS_PAGES);
  const std::int64_t page = sysconf(_SC_PAGE_SIZE);
  if (pages <= 0 || page <= 0) {
    return base::quantity::Bytes(std::numeric_limits<std::uint64_t>::max());
  }
  return base::quantity::Bytes(static_cast<std::uint64_t>(page)) *
         static_cast<std::uint64_t>(pages);
}

// A kInvalidArgument error for a film the product cannot take.
Error Refused(std::string message) {
  return {ErrorCode::kInvalidArgument, std::move(message)};
}

// A plane of an arriving film, with the plane that its pixels fold into.
struct ArrivingPlane {
  // The plane, as the arriving film lays it out.
  FilmPlane arriving;
  // The same plane, as the frame's film lays it out. None for the count
  // plane, which starts both films.
  std::optional<FilmPlane> whole;
};

// The plane that holds the float `offset` of a film laid out as `arriving`,
// which holds the planes of `whole` over other pixels. The count plane counts
// as a plane. None past the film's last float.
std::optional<ArrivingPlane> PlaneAt(const FilmLayout& arriving,
                                     const FilmLayout& whole,
                                     FilmFloatIndex offset) {
  if (offset < FilmFloatIndex() +
                   FloatsOf(arriving.pixels, base::quantity::ChannelCount(1))) {
    return ArrivingPlane{
        .arriving = FilmLayout::CountPlane(),
        .whole = std::nullopt,
    };
  }
  for (const auto& [plane, same] :
       std::views::zip(arriving.Planes(), whole.Planes())) {
    if (offset < plane.offset + FloatsOf(arriving.pixels, plane.channels)) {
      return ArrivingPlane{.arriving = plane, .whole = same};
    }
  }
  return std::nullopt;
}

// Whether the float `end` of a film laid out as `layout` starts a pixel of
// its plane, or ends the film. A chunk may end only there.
bool IsPixelBoundary(const FilmLayout& layout, FilmFloatIndex end) {
  const std::optional<ArrivingPlane> plane = PlaneAt(layout, layout, end);
  return !plane.has_value() ||
         (end - plane->arriving.offset).Value() %
                 std::max<std::uint64_t>(plane->arriving.channels.Value(), 1) ==
             0;
}

// The floats that a pixel of `plane` takes, at least 1.
std::size_t FloatsPerPixel(const FilmPlane& plane) {
  return static_cast<std::size_t>(std::max(plane.channels.Value(), 1U));
}

}  // namespace

std::expected<ProductFilm, Error> ProductFilm::Reserve(FilmFloatCount floats) {
  const Error refused(
      ErrorCode::kOutOfRange,
      std::format("cannot reserve two buffers of {} floats", floats));
  if (floats.Value() > std::vector<float>{}.max_size() / 2 ||
      base::quantity::BytesOf<float>(2 * floats.Value()) > MachineMemory()) {
    return std::unexpected(refused);
  }
  const auto size = static_cast<std::size_t>(floats.Value());
  return ProductFilm({
      std::vector<float>(size, 0.0F),
      std::vector<float>(size, 0.0F),
  });
}

base::quantity::Bytes ProductFilm::reserved_bytes() const {
  return base::quantity::BytesOf<float>(2 * buffers_.front().size());
}

std::expected<void, Error> ProductFilm::Start(const FilmLayout& layout,
                                              FilmImageTiles tiles) {
  if (layout.floats.Value() > buffers_.front().size()) {
    return std::unexpected(Refused(
        std::format("a frame's film of {} floats beyond the {} reserved",
                    layout.floats, buffers_.front().size())));
  }
  if (tiles.pixels() != layout.pixels) {
    return std::unexpected(
        Refused(std::format("image tiles of {} pixels for a film of {}",
                            tiles.pixels(), layout.pixels)));
  }
  layout_ = layout;
  tiles_ = std::move(tiles);
  // The means too: a pixel that no film of the frame reaches is empty in
  // its image, not the frame before's.
  std::ranges::fill(std::span(BufferOf(current_))
                        .first(static_cast<std::size_t>(layout.floats.Value())),
                    0.0F);
  folded_ = {};
  films_ = PartialFilmCount();
  granted_.reset();
  waiting_.clear();
  arriving_.reset();
  return {};
}

std::expected<void, Error> ProductFilm::Resume(const ZonePasses& folded,
                                               std::span<const float> film) {
  if (film.size() != layout_.floats.Value()) {
    return std::unexpected(
        Refused(std::format("a checkpoint's film of {} floats, the frame's {}",
                            film.size(), layout_.floats)));
  }
  if (!folded_.IsEmpty() || arriving_.has_value()) {
    return std::unexpected(
        Refused("a checkpoint's film after the frame's first film"));
  }
  std::ranges::copy(film, BufferOf(current_).begin());
  folded_ = folded;
  return {};
}

ProductFilm::Answer ProductFilm::Ready(base::identity::RenderNodeId sender) {
  if (!granted_.has_value() && waiting_.empty()) {
    granted_ = sender;
    return Answer::kSend;
  }
  waiting_.push_back(sender);
  return Answer::kWait;
}

std::optional<base::identity::RenderNodeId> ProductFilm::GrantNext() {
  if (granted_.has_value() || waiting_.empty()) {
    return std::nullopt;
  }
  granted_ = waiting_.front();
  waiting_.pop_front();
  return granted_;
}

std::expected<void, Error> ProductFilm::Begin(
    base::identity::RenderNodeId sender, const ZonePasses& passes,
    FilmFloatCount floats) {
  if (granted_ != sender || arriving_.has_value()) {
    return std::unexpected(Refused(
        std::format("a film from render node {}, not granted", sender)));
  }
  if (passes.IsEmpty() || !tiles_.Contains(passes)) {
    return std::unexpected(Refused(std::format(
        "a film of no zone, or of one beyond the frame's {} image tiles",
        tiles_.size())));
  }
  const FilmLayout layout = LayoutOver(layout_, tiles_.PixelsOf(passes));
  if (floats != layout.floats) {
    return std::unexpected(Refused(std::format(
        "a film of {} floats for zones of {}", floats, layout.floats)));
  }
  arriving_ = Arriving{
      .sender = sender,
      .passes = passes,
      .layout = layout,
      .folded_floats = FilmFloatCount(),
      .walk = ZoneWalk(),
  };
  return {};
}

std::expected<bool, Error> ProductFilm::Fold(
    base::identity::RenderNodeId sender, std::span<const std::byte> bytes) {
  if (!arriving_.has_value() || arriving_->sender != sender) {
    return std::unexpected(Refused(
        std::format("a chunk from render node {}, with no film", sender)));
  }
  Arriving& arriving = *arriving_;
  const FilmFloatCount count(bytes.size() / sizeof(float));
  const FilmFloatIndex start = FilmFloatIndex() + arriving.folded_floats;
  if (count > arriving.layout.floats - arriving.folded_floats) {
    return std::unexpected(Refused(std::format(
        "a chunk of {} bytes beyond the film's floats", bytes.size())));
  }
  if (bytes.size() % sizeof(float) != 0 ||
      !IsPixelBoundary(arriving.layout, start + count)) {
    return std::unexpected(Refused(std::format(
        "a chunk of {} bytes ending within a pixel", bytes.size())));
  }
  CopyChunk(bytes);
  FoldChunk(arriving, start);
  arriving.folded_floats += count;
  if (arriving.folded_floats < arriving.layout.floats) {
    return false;
  }
  Accept(arriving.passes);
  folded_.Add(arriving.passes);
  films_ += PartialFilmCount(1);
  arriving_.reset();
  granted_.reset();
  return true;
}

bool ProductFilm::IsWaiting(base::identity::RenderNodeId sender) const {
  return std::ranges::find(waiting_, sender) != waiting_.end();
}

ZonePasses ProductFilm::Drop(base::identity::RenderNodeId sender) {
  std::erase(waiting_, sender);
  if (granted_ != sender) {
    return {};
  }
  granted_.reset();
  if (!arriving_.has_value()) {
    return {};
  }
  ZonePasses interrupted = std::move(arriving_->passes);
  arriving_.reset();
  return interrupted;
}

ZonePasses ProductFilm::ArrivingFrom(
    base::identity::RenderNodeId sender) const {
  if (!arriving_.has_value() || arriving_->sender != sender) {
    return {};
  }
  return arriving_->passes;
}

std::span<const float> ProductFilm::film() const {
  return std::span(BufferOf(current_))
      .first(static_cast<std::size_t>(layout_.floats.Value()));
}

void ProductFilm::CopyChunk(std::span<const std::byte> bytes) {
  chunk_.resize(bytes.size() / sizeof(float));
  std::size_t index = 0;
  for (float& value : chunk_) {
    std::array<std::byte, sizeof(float)> raw{};
    std::ranges::copy(bytes.subspan(index * sizeof(float), sizeof(float)),
                      raw.begin());
    value = std::bit_cast<float>(raw);
    ++index;
  }
}

void ProductFilm::FoldChunk(Arriving& arriving, FilmFloatIndex start) {
  const FilmFloatIndex end = start + FilmFloatCount(chunk_.size());
  FilmFloatIndex offset = start;
  while (offset < end) {
    // Fold checked that the chunk is within the film. So some plane holds
    // the float.
    const std::optional<ArrivingPlane> plane =
        PlaneAt(arriving.layout, layout_, offset);
    if (!plane.has_value()) {
      return;
    }
    if (offset == plane->arriving.offset) {
      // A plane holds the pixels of the film's zones from the first on.
      arriving.walk = ZoneWalk();
    }
    const FilmFloatIndex segment_end = std::min(
        end, plane->arriving.offset +
                 FloatsOf(arriving.layout.pixels, plane->arriving.channels));
    FoldSegment(arriving, plane->whole,
                std::span<const float>(chunk_).subspan(
                    static_cast<std::size_t>((offset - start).Value()),
                    static_cast<std::size_t>((segment_end - offset).Value())));
    offset = segment_end;
  }
}

void ProductFilm::FoldSegment(Arriving& arriving,
                              const std::optional<FilmPlane>& plane,
                              std::span<const float> segment) {
  const std::size_t channels = plane.has_value() ? FloatsPerPixel(*plane) : 1;
  std::span<const float> rest = segment;
  while (!rest.empty()) {
    const PixelRun run =
        tiles_.Take(arriving.passes, arriving.walk,
                    base::quantity::PixelCount(rest.size() / channels));
    UMBRA_ASSERT(!run.IsEmpty(),
                 "Begin sizes a film by the pixels of its zones, and no chunk "
                 "ends within a pixel");
    const std::span<const float> floats =
        rest.first(static_cast<std::size_t>(run.count.Value()) * channels);
    if (plane.has_value()) {
      FoldMeans(*plane, run, floats);
    } else {
      FoldCounts(run, floats);
    }
    rest = rest.subspan(floats.size());
  }
}

void ProductFilm::FoldCounts(const PixelRun& run,
                             std::span<const float> chunk) {
  const std::size_t first = run.first.Position();
  const std::span<const float> current(BufferOf(current_));
  const std::span<float> second(BufferOf(Other(current_)));
  for (const auto& [into, held, added] :
       std::views::zip(second.subspan(first, chunk.size()),
                       current.subspan(first, chunk.size()), chunk)) {
    into = CountOf(SamplesOf(held) + SamplesOf(added));
  }
}

void ProductFilm::FoldMeans(const FilmPlane& plane, const PixelRun& run,
                            std::span<const float> chunk) {
  const std::span<const float> current(BufferOf(current_));
  const std::span<float> second(BufferOf(Other(current_)));
  const std::size_t pixel = run.first.Position();
  const auto pixels = static_cast<std::size_t>(run.count.Value());
  const std::size_t first =
      plane.offset.Position() + (pixel * FloatsPerPixel(plane));
  const std::span<const float> held = current.subspan(pixel, pixels);
  added_.resize(pixels);
  for (const auto& [added, before, total] :
       std::views::zip(added_, held, second.subspan(pixel, pixels))) {
    added = CountOf(SamplesOf(total) - SamplesOf(before));
  }
  FoldPixels(plane, current.subspan(first, chunk.size()), chunk,
             {.held = held, .added = added_},
             second.subspan(first, chunk.size()));
}

void ProductFilm::Accept(const ZonePasses& passes) {
  const Buffer other = Other(current_);
  const std::span<const float> second(BufferOf(other));
  const std::span<float> current(BufferOf(current_));
  ZoneWalk walk;
  for (PixelRun run = tiles_.Take(passes, walk, kWholeRow); !run.IsEmpty();
       run = tiles_.Take(passes, walk, kWholeRow)) {
    const std::size_t pixel = run.first.Position();
    const auto pixels = static_cast<std::size_t>(run.count.Value());
    std::ranges::copy(second.subspan(pixel, pixels),
                      current.subspan(pixel, pixels).begin());
    for (const FilmPlane& plane : layout_.Planes()) {
      const std::size_t channels = FloatsPerPixel(plane);
      const std::size_t first = plane.offset.Position() + (pixel * channels);
      std::ranges::copy(second.subspan(first, pixels * channels),
                        current.subspan(first, pixels * channels).begin());
    }
  }
}

}  // namespace umbra::contract::film
