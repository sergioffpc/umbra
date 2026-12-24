// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the films of the merge benchmarks are made and copied. See
// benchmarks/fixtures/films.h.
//
// 1. FilmLayoutOf lays out one film as one array of floats. The counts come
//    first, one float for each of the w·h pixels. The planes of the vars
//    follow, one after another. A var of c channels takes w·h·c floats.
// 2. Affordable reads MemAvailable from /proc/meminfo. That is the memory that
//    Linux can hand out without swapping. It includes the copies of files that
//    Linux keeps in memory and may drop.
// 3. CopyRate times the copy of all the films, again and again, and keeps the
//    median time.

#include "fixtures/films.h"

#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/product/image.h"

namespace umbra::fixtures {
namespace {

// The vars of a film of 4: the color, then what a denoiser reads beside it.
constexpr std::array<contract::film::FilmPlane, 4> kFourVars = {{
    {.offset = contract::film::FilmFloatIndex(),
     .channels = base::quantity::ChannelCount(4),
     .source = contract::product::VarSource::kColor},
    {.offset = contract::film::FilmFloatIndex(),
     .channels = base::quantity::ChannelCount(3),
     .source = contract::product::VarSource::kAlbedo},
    {.offset = contract::film::FilmFloatIndex(),
     .channels = base::quantity::ChannelCount(1),
     .source = contract::product::VarSource::kDepth},
    {.offset = contract::film::FilmFloatIndex(),
     .channels = base::quantity::ChannelCount(3),
     .source = contract::product::VarSource::kNormal},
}};

// The least time for which CopyRate repeats the copy of the films.
constexpr std::chrono::duration<double> kCopyTime{0.2};
// The fewest copies that CopyRate takes its median of.
constexpr std::size_t kCopyPasses = 3;

}  // namespace

contract::film::FilmLayout FilmLayoutOf(std::uint32_t height,
                                        std::uint32_t vars) {
  const std::uint64_t pixels =
      std::uint64_t{height} * 16 / 9 * std::uint64_t{height};
  const std::size_t count = vars == kFourVars.size() ? kFourVars.size() : 1;
  contract::film::FilmLayout layout;
  layout.pixels = base::quantity::PixelCount(pixels);
  layout.floats = contract::film::FilmFloatCount(pixels);
  for (std::size_t index = 0; index < count; ++index) {
    contract::film::FilmPlane plane = kFourVars.at(index);
    plane.offset = contract::film::FilmFloatIndex() + layout.floats;
    layout.storage.at(index) = plane;
    layout.floats += contract::film::FloatsOf(layout.pixels, plane.channels);
  }
  layout.count = contract::film::PlaneCount(static_cast<std::uint32_t>(count));
  return layout;
}

std::vector<contract::product::FilmVar> FilmVarsOver(
    const contract::film::FilmLayout& layout, std::span<float> buffer) {
  std::vector<contract::product::FilmVar> vars;
  const std::span<const contract::film::FilmPlane> planes = layout.Planes();
  for (std::size_t index = 0; index < planes.size(); ++index) {
    const contract::film::FilmFloatIndex end =
        index + 1 < planes.size()
            ? planes[index + 1].offset
            : contract::film::FilmFloatIndex() + layout.floats;
    vars.push_back({
        .source = planes[index].source,
        .pixels = buffer.subspan(planes[index].offset.Position(),
                                 (end - planes[index].offset).Value()),
        .channels = planes[index].channels,
    });
  }
  return vars;
}

bool Affordable(base::quantity::Bytes bytes) {
  std::ifstream meminfo("/proc/meminfo");
  std::string key;
  std::uint64_t kibibytes = 0;
  std::string unit;
  while (meminfo >> key >> kibibytes >> unit) {
    if (key == "MemAvailable:") {
      return bytes <= kibibytes * base::quantity::kKiB / 2U;
    }
  }
  return true;
}

double CopyRate(std::span<const std::span<const float>> films,
                std::span<float> into) {
  using Clock = std::chrono::steady_clock;
  std::uint64_t bytes = 0;
  for (const std::span<const float> film : films) {
    bytes += film.size_bytes();
  }
  std::vector<double> seconds;
  const Clock::time_point start = Clock::now();
  while (seconds.size() < kCopyPasses || Clock::now() - start < kCopyTime) {
    const Clock::time_point before = Clock::now();
    for (const std::span<const float> film : films) {
      std::ranges::copy(film, into.begin());
      benchmark::ClobberMemory();
    }
    seconds.push_back(
        std::chrono::duration<double>(Clock::now() - before).count());
  }
  const auto median =
      seconds.begin() + static_cast<std::ptrdiff_t>(seconds.size() / 2);
  std::ranges::nth_element(seconds, median);
  return static_cast<double>(bytes) / *median;
}

void ReportMergeRates(benchmark::State& state, base::quantity::Bytes bytes,
                      std::chrono::duration<double> loop, double copy_rate) {
  const auto iterations = static_cast<double>(state.iterations());
  state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations()) *
                          static_cast<std::int64_t>(bytes.Value()));
  const double rate =
      iterations * static_cast<double>(bytes.Value()) / loop.count();
  state.counters["roofline"] =
      benchmark::Counter(base::quantity::kHundredths * rate / copy_rate);
}

}  // namespace umbra::fixtures
