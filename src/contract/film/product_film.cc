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
// 3. Fold copies the floats out of a chunk's bytes before it reads them. The
//    bytes lie in a received message, where a float may start at an address
//    that is not aligned for one, and C++ may not read it there. The copy goes
//    into a buffer that all chunks reuse. A chunk must end at the end of a
//    pixel. The chunk before did too, so this one starts at the start of a
//    pixel.
// 4. The chunk folds into the second buffer, from the float where the chunk
//    before ended:
//    a. The chunk is cut into one segment per plane it crosses.
//    b. A segment of the count plane writes each pixel's n + m.
//    c. A segment of a var's plane folds as the plane's fold kind says
//       (FoldPixels). n is the current buffer's count, and m the second
//       buffer's count less n. The difference is exact, since counts are whole
//       numbers of at most 2²⁴.
// 5. The film's last float swaps the two buffers, and adds the film's passes to
//    the folded ones. Begin checked that none of them was folded already. The
//    code asserts it too, since a pass folded twice would count its samples
//    twice.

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

// Adds the passes of `ranges`, of a film folded whole, to `folded`.
// `folded` holds none of them before.
void AddFolded(const ZonePasses& ranges, ZonePasses& folded) {
  UMBRA_ASSERT(CanJoin(folded, ranges),
               "Begin refused a film holding a pass folded already, and "
               "nothing else folds while it arrives, so its passes all add");
  folded.Add(ranges);
}

// Whether `folded` can take every zone of `ranges`: each is one of its zones,
// or apart from all of them.
bool CanTakeZones(const ZonePasses& folded, const ZonePasses& ranges) {
  return std::ranges::all_of(ranges.zones(), [&folded](const ZoneRanges& held) {
    return folded.CanTake(held.zone);
  });
}

// A kInvalidArgument error for a film the product cannot take.
Error Refused(std::string message) {
  return {ErrorCode::kInvalidArgument, std::move(message)};
}

// The plane that holds the float `offset` of a film laid out as `layout`.
// The count plane counts as a plane. None past the film's last float.
std::optional<FilmPlane> PlaneAt(const FilmLayout& layout,
                                 FilmFloatIndex offset) {
  if (offset < FilmFloatIndex() +
                   FloatsOf(layout.pixels, base::quantity::ChannelCount(1))) {
    return FilmLayout::CountPlane();
  }
  for (const FilmPlane& plane : layout.Planes()) {
    if (offset < plane.offset + FloatsOf(layout.pixels, plane.channels)) {
      return plane;
    }
  }
  return std::nullopt;
}

// Whether the float `end` of a film laid out as `layout` starts a pixel of
// its plane, or ends the film. A chunk may end only there.
bool IsPixelBoundary(const FilmLayout& layout, FilmFloatIndex end) {
  const std::optional<FilmPlane> plane = PlaneAt(layout, end);
  return !plane.has_value() ||
         (end - plane->offset).Value() %
                 std::max<std::uint64_t>(plane->channels.Value(), 1) ==
             0;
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

std::expected<void, Error> ProductFilm::Start(const FilmLayout& layout) {
  if (layout.floats.Value() > buffers_.front().size()) {
    return std::unexpected(Refused(
        std::format("a frame's film of {} floats beyond the {} reserved",
                    layout.floats, buffers_.front().size())));
  }
  layout_ = layout;
  std::ranges::fill(std::span(BufferOf(current_))
                        .first(static_cast<std::size_t>(layout.pixels.Value())),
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
    base::identity::RenderNodeId sender, const ZonePasses& ranges,
    FilmFloatCount floats) {
  if (granted_ != sender || arriving_.has_value()) {
    return std::unexpected(Refused(
        std::format("a film from render node {}, not granted", sender)));
  }
  if (floats != layout_.floats) {
    return std::unexpected(Refused(std::format(
        "a film of {} floats for a frame of {}", floats, layout_.floats)));
  }
  if (!CanTakeZones(folded_, ranges) || !CanJoin(folded_, ranges)) {
    return std::unexpected(
        Refused(std::format("a film from render node {} of passes folded "
                            "already",
                            sender)));
  }
  arriving_ = Arriving{
      .sender = sender,
      .ranges = ranges,
      .folded_floats = FilmFloatCount(),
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
  if (count > layout_.floats - arriving.folded_floats) {
    return std::unexpected(Refused(std::format(
        "a chunk of {} bytes beyond the film's floats", bytes.size())));
  }
  if (bytes.size() % sizeof(float) != 0 ||
      !IsPixelBoundary(layout_, start + count)) {
    return std::unexpected(Refused(std::format(
        "a chunk of {} bytes ending within a pixel", bytes.size())));
  }
  CopyChunk(bytes);
  FoldChunk(start);
  arriving.folded_floats += count;
  if (arriving.folded_floats < layout_.floats) {
    return false;
  }
  current_ = Other(current_);
  AddFolded(arriving.ranges, folded_);
  films_ += PartialFilmCount(1);
  arriving_.reset();
  granted_.reset();
  return true;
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
  ZonePasses interrupted = std::move(arriving_->ranges);
  arriving_.reset();
  return interrupted;
}

ZonePasses ProductFilm::ArrivingFrom(
    base::identity::RenderNodeId sender) const {
  if (!arriving_.has_value() || arriving_->sender != sender) {
    return {};
  }
  return arriving_->ranges;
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

void ProductFilm::FoldChunk(FilmFloatIndex start) {
  const FilmFloatIndex end = start + FilmFloatCount(chunk_.size());
  FilmFloatIndex offset = start;
  while (offset < end) {
    // Fold checked that the chunk is within the film. So some plane holds
    // the float.
    const std::optional<FilmPlane> plane = PlaneAt(layout_, offset);
    if (!plane.has_value()) {
      return;
    }
    const FilmFloatIndex segment_end = std::min(
        end, plane->offset + FloatsOf(layout_.pixels, plane->channels));
    const std::span<const float> segment =
        std::span<const float>(chunk_).subspan(
            static_cast<std::size_t>((offset - start).Value()),
            static_cast<std::size_t>((segment_end - offset).Value()));
    if (plane->offset == FilmFloatIndex() &&
        layout_.pixels > base::quantity::PixelCount()) {
      FoldCounts(offset, segment);
    } else {
      FoldMeans(*plane, offset, segment);
    }
    offset = segment_end;
  }
}

void ProductFilm::FoldCounts(FilmFloatIndex offset,
                             std::span<const float> chunk) {
  const std::size_t first = offset.Position();
  const std::span<const float> current(BufferOf(current_));
  const std::span<float> second(BufferOf(Other(current_)));
  for (const auto& [into, held, added] :
       std::views::zip(second.subspan(first, chunk.size()),
                       current.subspan(first, chunk.size()), chunk)) {
    into = CountOf(SamplesOf(held) + SamplesOf(added));
  }
}

void ProductFilm::FoldMeans(const FilmPlane& plane, FilmFloatIndex offset,
                            std::span<const float> chunk) {
  const std::span<const float> current(BufferOf(current_));
  const std::span<float> second(BufferOf(Other(current_)));
  const std::size_t first = offset.Position();
  const auto channels =
      static_cast<std::size_t>(std::max(plane.channels.Value(), 1U));
  const std::size_t pixel = (first - plane.offset.Position()) / channels;
  const std::size_t pixels = chunk.size() / channels;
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

}  // namespace umbra::contract::film
