// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a product's partial films fold into the coordinator's double buffer.
// Why the fold is the mean of the films weighted by their passes, and why
// it is double-buffered, is in include/umbra/coordinator/film_fold.h.
//
// 1. The films are allocated whole at Reserve, and zeroed, so that their
//    pages are the process's before the run starts; a size beyond what a
//    vector can hold, or beyond the machine's memory, fails there, before
//    any allocation: built without exceptions, the coordinator cannot catch
//    an allocation the system refuses, which ends it.
// 2. A chunk's bytes lie in a received message, at whatever alignment its
//    header left them: each float is copied out of them before it is read.
// 3. A chunk folds into the second film the floats it carries, at the
//    offset the chunks before it reached; the film's last float swaps the
//    two films and adds its passes to those folded.

#include "umbra/coordinator/film_fold.h"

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
#include "umbra/device/film.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::coordinator {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The machine's physical memory, in bytes; the largest number when it
// cannot be read.
std::uint64_t MachineMemoryBytes() {
  const std::int64_t pages = sysconf(_SC_PHYS_PAGES);
  const std::int64_t page = sysconf(_SC_PAGE_SIZE);
  if (pages <= 0 || page <= 0) {
    return std::numeric_limits<std::uint64_t>::max();
  }
  return static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(page);
}

// A refusal of what a film of the product cannot be: kInvalidArgument.
Error Refused(std::string message) {
  return {ErrorCode::kInvalidArgument, std::move(message)};
}

}  // namespace

std::expected<FilmFold, Error> FilmFold::Reserve(std::uint64_t floats) {
  const Error refused(
      ErrorCode::kOutOfRange,
      std::format("cannot reserve two films of {} floats", floats));
  if (floats > std::vector<float>{}.max_size() / 2 ||
      2 * floats * sizeof(float) > MachineMemoryBytes()) {
    return std::unexpected(refused);
  }
  const auto size = static_cast<std::size_t>(floats);
  return FilmFold({
      std::vector<float>(size, 0.0F),
      std::vector<float>(size, 0.0F),
  });
}

std::uint64_t FilmFold::reserved_bytes() const {
  return 2 * buffers_.front().size() * sizeof(float);
}

std::expected<void, Error> FilmFold::Start(std::uint64_t floats) {
  if (floats > buffers_.front().size()) {
    return std::unexpected(Refused(
        std::format("a frame's film of {} floats beyond the {} reserved",
                    floats, buffers_.front().size())));
  }
  floats_ = floats;
  folded_ = {};
  films_ = 0;
  granted_.reset();
  waiting_.clear();
  arriving_.reset();
  return {};
}

std::expected<void, Error> FilmFold::Resume(const device::PassRanges& folded,
                                            std::span<const float> film) {
  if (film.size() != floats_) {
    return std::unexpected(
        Refused(std::format("a checkpoint's film of {} floats, the frame's {}",
                            film.size(), floats_)));
  }
  if (folded_.passes() > 0 || arriving_.has_value()) {
    return std::unexpected(
        Refused("a checkpoint's film after the frame's first film"));
  }
  std::ranges::copy(film, buffers_.at(current_).begin());
  folded_ = folded;
  return {};
}

FilmFold::Answer FilmFold::Ready(std::uint32_t sender) {
  if (!granted_.has_value() && waiting_.empty()) {
    granted_ = sender;
    return Answer::kSend;
  }
  waiting_.push_back(sender);
  return Answer::kWait;
}

std::optional<std::uint32_t> FilmFold::GrantNext() {
  if (granted_.has_value() || waiting_.empty()) {
    return std::nullopt;
  }
  granted_ = waiting_.front();
  waiting_.pop_front();
  return granted_;
}

std::expected<void, Error> FilmFold::Begin(std::uint32_t sender,
                                           const device::PassRanges& ranges,
                                           std::uint64_t floats) {
  if (granted_ != sender || arriving_.has_value()) {
    return std::unexpected(Refused(
        std::format("a film from render node {}, not granted", sender)));
  }
  if (floats != floats_) {
    return std::unexpected(Refused(
        std::format("a film of {} floats for a frame of {}", floats, floats_)));
  }
  device::PassRanges all = folded_;
  all.Add(ranges);
  if (all.passes() != folded_.passes() + ranges.passes()) {
    return std::unexpected(
        Refused(std::format("a film from render node {} of passes folded "
                            "already",
                            sender)));
  }
  arriving_ = Arriving{.sender = sender, .ranges = ranges, .folded_floats = 0};
  return {};
}

std::expected<bool, Error> FilmFold::Fold(std::uint32_t sender,
                                          std::span<const std::byte> bytes) {
  if (!arriving_.has_value() || arriving_->sender != sender) {
    return std::unexpected(Refused(
        std::format("a chunk from render node {}, with no film", sender)));
  }
  const std::uint64_t count = bytes.size() / sizeof(float);
  if (bytes.size() % sizeof(float) != 0 ||
      count > floats_ - arriving_->folded_floats) {
    return std::unexpected(Refused(std::format(
        "a chunk of {} bytes beyond the film's floats", bytes.size())));
  }
  const device::PassCounts counts{
      .before = folded_.passes(),
      .batch = arriving_->ranges.passes(),
  };
  const auto offset = static_cast<std::size_t>(arriving_->folded_floats);
  const std::span<const float> current =
      std::span(buffers_.at(current_)).subspan(offset);
  const std::span<float> second =
      std::span(buffers_.at(1 - current_)).subspan(offset);
  const auto floats = static_cast<std::size_t>(count);
  std::size_t index = 0;
  for (const auto& [into, mean] :
       std::views::zip(second.first(floats), current.first(floats))) {
    std::array<std::byte, sizeof(float)> raw{};
    std::ranges::copy(bytes.subspan(index * sizeof(float), sizeof(float)),
                      raw.begin());
    into = device::UpdateMean(mean, std::bit_cast<float>(raw), counts);
    ++index;
  }
  arriving_->folded_floats += count;
  if (arriving_->folded_floats < floats_) {
    return false;
  }
  current_ = 1 - current_;
  folded_.Add(arriving_->ranges);
  ++films_;
  arriving_.reset();
  granted_.reset();
  return true;
}

device::PassRanges FilmFold::Drop(std::uint32_t sender) {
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

std::span<const float> FilmFold::film() const {
  return std::span(buffers_.at(current_))
      .first(static_cast<std::size_t>(floats_));
}

}  // namespace umbra::coordinator
