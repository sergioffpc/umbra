// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a product's partial films fold into its product film, a double
// buffer. include/umbra/coordinator/product_film.h explains why the fold is
// the mean of the films weighted by their counts. It also explains why the
// fold is double-buffered.
//
// 1. Reserve allocates the films whole, and zeroes them. So their pages
//    belong to the process before the run starts. Reserve fails before any
//    allocation when a size is beyond what a vector can hold, or beyond the
//    machine's memory. The coordinator node is built without exceptions. So it
//    cannot catch an allocation the system refuses, and that refusal would
//    end it.
// 2. Start zeroes the current buffer's count plane. A frame starts with no
//    sample in any pixel, whatever the frame before left there.
// 3. A chunk's bytes lie in a received message, at whatever alignment the
//    message header left them. So the coordinator node copies the floats out,
//    into a buffer reused from chunk to chunk, before it reads them. A
//    chunk must end on a pixel of the plane it ends in. The chunk before
//    ended on a pixel too, so this chunk starts on one.
// 4. A chunk folds its floats into the second buffer, at the offset the
//    chunks before it reached:
//    a. The chunk is cut into one segment per plane it crosses.
//    b. A segment of the count plane writes each pixel's n + m.
//    c. A segment of a render var's plane folds its pixels as the plane's
//       fold kind says (device::FoldPixels). n comes from the current buffer,
//       and m is the second buffer's count less n. The difference is exact,
//       since counts are whole numbers of at most 2²⁴.
// 5. The film's last float swaps the two films. It adds the film's passes
//    to the folded passes. Begin checked that none of them is folded
//    already. The code asserts it too, since a pass folded twice would
//    weigh its samples twice.

#include "umbra/coordinator/product_film.h"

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

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::coordinator {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The machine's physical memory, in bytes. The largest number when the
// memory cannot be read.
std::uint64_t MachineMemoryBytes() {
  const std::int64_t pages = sysconf(_SC_PHYS_PAGES);
  const std::int64_t page = sysconf(_SC_PAGE_SIZE);
  if (pages <= 0 || page <= 0) {
    return std::numeric_limits<std::uint64_t>::max();
  }
  return static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(page);
}

// Adds the passes of `ranges`, of a film folded whole, to `folded`.
// `folded` holds none of them before.
void AddFolded(const device::PassRanges& ranges, device::PassRanges& folded) {
  const std::uint32_t before = folded.passes();
  folded.Add(ranges);
  UMBRA_ASSERT(folded.passes() == before + ranges.passes(),
               "Begin refused a film holding a pass folded already, and "
               "nothing else folds while it arrives, so its passes all add");
}

// A kInvalidArgument error for a film the product cannot take.
Error Refused(std::string message) {
  return {ErrorCode::kInvalidArgument, std::move(message)};
}

// The plane that holds the float `offset` of a film laid out as `layout`.
// The count plane counts as a plane. None past the film's last float.
std::optional<device::FilmPlane> PlaneAt(const device::FilmLayout& layout,
                                         std::uint64_t offset) {
  if (offset < layout.pixels) {
    return device::FilmLayout::CountPlane();
  }
  for (const device::FilmPlane& plane : layout.Planes()) {
    if (offset < plane.offset + (layout.pixels * plane.channels)) {
      return plane;
    }
  }
  return std::nullopt;
}

// Whether the float `end` of a film laid out as `layout` starts a pixel of
// its plane, or ends the film. A chunk may end only there.
bool IsPixelBoundary(const device::FilmLayout& layout, std::uint64_t end) {
  const std::optional<device::FilmPlane> plane = PlaneAt(layout, end);
  return !plane.has_value() ||
         (end - plane->offset) % std::max(plane->channels, 1U) == 0;
}

}  // namespace

std::expected<ProductFilm, Error> ProductFilm::Reserve(std::uint64_t floats) {
  const Error refused(
      ErrorCode::kOutOfRange,
      std::format("cannot reserve two buffers of {} floats", floats));
  if (floats > std::vector<float>{}.max_size() / 2 ||
      2 * floats * sizeof(float) > MachineMemoryBytes()) {
    return std::unexpected(refused);
  }
  const auto size = static_cast<std::size_t>(floats);
  return ProductFilm({
      std::vector<float>(size, 0.0F),
      std::vector<float>(size, 0.0F),
  });
}

std::uint64_t ProductFilm::reserved_bytes() const {
  return 2 * buffers_.front().size() * sizeof(float);
}

std::expected<void, Error> ProductFilm::Start(
    const device::FilmLayout& layout) {
  if (layout.floats > buffers_.front().size()) {
    return std::unexpected(Refused(
        std::format("a frame's film of {} floats beyond the {} reserved",
                    layout.floats, buffers_.front().size())));
  }
  layout_ = layout;
  std::ranges::fill(std::span(buffers_.at(current_))
                        .first(static_cast<std::size_t>(layout.pixels)),
                    0.0F);
  folded_ = {};
  films_ = 0;
  granted_.reset();
  waiting_.clear();
  arriving_.reset();
  return {};
}

std::expected<void, Error> ProductFilm::Resume(const device::PassRanges& folded,
                                               std::span<const float> film) {
  if (film.size() != layout_.floats) {
    return std::unexpected(
        Refused(std::format("a checkpoint's film of {} floats, the frame's {}",
                            film.size(), layout_.floats)));
  }
  if (folded_.passes() > 0 || arriving_.has_value()) {
    return std::unexpected(
        Refused("a checkpoint's film after the frame's first film"));
  }
  std::ranges::copy(film, buffers_.at(current_).begin());
  folded_ = folded;
  return {};
}

ProductFilm::Answer ProductFilm::Ready(std::uint32_t sender) {
  if (!granted_.has_value() && waiting_.empty()) {
    granted_ = sender;
    return Answer::kSend;
  }
  waiting_.push_back(sender);
  return Answer::kWait;
}

std::optional<std::uint32_t> ProductFilm::GrantNext() {
  if (granted_.has_value() || waiting_.empty()) {
    return std::nullopt;
  }
  granted_ = waiting_.front();
  waiting_.pop_front();
  return granted_;
}

std::expected<void, Error> ProductFilm::Begin(std::uint32_t sender,
                                              const device::PassRanges& ranges,
                                              std::uint64_t floats) {
  if (granted_ != sender || arriving_.has_value()) {
    return std::unexpected(Refused(
        std::format("a film from render node {}, not granted", sender)));
  }
  if (floats != layout_.floats) {
    return std::unexpected(Refused(std::format(
        "a film of {} floats for a frame of {}", floats, layout_.floats)));
  }
  device::PassRanges all = folded_;
  all.Add(ranges);
  // The check subtracts, since the sum of two pass counts may overflow.
  if (all.passes() - folded_.passes() != ranges.passes()) {
    return std::unexpected(
        Refused(std::format("a film from render node {} of passes folded "
                            "already",
                            sender)));
  }
  arriving_ = Arriving{.sender = sender, .ranges = ranges, .folded_floats = 0};
  return {};
}

std::expected<bool, Error> ProductFilm::Fold(std::uint32_t sender,
                                             std::span<const std::byte> bytes) {
  if (!arriving_.has_value() || arriving_->sender != sender) {
    return std::unexpected(Refused(
        std::format("a chunk from render node {}, with no film", sender)));
  }
  Arriving& arriving = *arriving_;
  const std::uint64_t count = bytes.size() / sizeof(float);
  const std::uint64_t start = arriving.folded_floats;
  if (bytes.size() % sizeof(float) != 0 || count > layout_.floats - start ||
      !IsPixelBoundary(layout_, start + count)) {
    return std::unexpected(
        Refused(std::format("a chunk of {} bytes beyond the film's floats, or "
                            "ending within a pixel",
                            bytes.size())));
  }
  CopyChunk(bytes);
  FoldChunk(start);
  arriving.folded_floats += count;
  if (arriving.folded_floats < layout_.floats) {
    return false;
  }
  current_ = 1 - current_;
  AddFolded(arriving.ranges, folded_);
  ++films_;
  arriving_.reset();
  granted_.reset();
  return true;
}

device::PassRanges ProductFilm::Drop(std::uint32_t sender) {
  std::erase(waiting_, sender);
  if (granted_ != sender) {
    return {};
  }
  granted_.reset();
  if (!arriving_.has_value()) {
    return {};
  }
  device::PassRanges interrupted = std::move(arriving_->ranges);
  arriving_.reset();
  return interrupted;
}

std::span<const float> ProductFilm::film() const {
  return std::span(buffers_.at(current_))
      .first(static_cast<std::size_t>(layout_.floats));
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

void ProductFilm::FoldChunk(std::uint64_t start) {
  const std::uint64_t end = start + chunk_.size();
  std::uint64_t offset = start;
  while (offset < end) {
    // Fold checked that the chunk is within the film. So some plane holds
    // the float.
    const std::optional<device::FilmPlane> plane = PlaneAt(layout_, offset);
    if (!plane.has_value()) {
      return;
    }
    const std::uint64_t segment_end =
        std::min(end, plane->offset + (layout_.pixels * plane->channels));
    const std::span<const float> segment =
        std::span<const float>(chunk_).subspan(
            static_cast<std::size_t>(offset - start),
            static_cast<std::size_t>(segment_end - offset));
    if (plane->offset == 0 && layout_.pixels > 0) {
      FoldCounts(offset, segment);
    } else {
      FoldMeans(*plane, offset, segment);
    }
    offset = segment_end;
  }
}

void ProductFilm::FoldCounts(std::uint64_t offset,
                             std::span<const float> chunk) {
  const auto first = static_cast<std::size_t>(offset);
  const std::span<const float> current(buffers_.at(current_));
  const std::span<float> second(buffers_.at(1 - current_));
  for (const auto& [into, held, added] :
       std::views::zip(second.subspan(first, chunk.size()),
                       current.subspan(first, chunk.size()), chunk)) {
    into =
        static_cast<float>(device::SamplesOf(held) + device::SamplesOf(added));
  }
}

void ProductFilm::FoldMeans(const device::FilmPlane& plane,
                            std::uint64_t offset,
                            std::span<const float> chunk) {
  const std::span<const float> current(buffers_.at(current_));
  const std::span<float> second(buffers_.at(1 - current_));
  const auto first = static_cast<std::size_t>(offset);
  const auto channels = static_cast<std::size_t>(std::max(plane.channels, 1U));
  const std::size_t pixel =
      (first - static_cast<std::size_t>(plane.offset)) / channels;
  const std::size_t pixels = chunk.size() / channels;
  const std::span<const float> held = current.subspan(pixel, pixels);
  added_.resize(pixels);
  for (const auto& [added, before, total] :
       std::views::zip(added_, held, second.subspan(pixel, pixels))) {
    added = static_cast<float>(device::SamplesOf(total) -
                               device::SamplesOf(before));
  }
  device::FoldPixels(plane, current.subspan(first, chunk.size()), chunk,
                     {.held = held, .added = added_},
                     second.subspan(first, chunk.size()));
}

}  // namespace umbra::coordinator
