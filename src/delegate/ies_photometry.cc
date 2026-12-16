// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The parse of an IES profile's photometry, through pxrIES, checked into the
// candela table a light holds. What a profile is, its type C angles and its
// power are explained in src/delegate/ies_profile.h.
//
// How the photometry is parsed:
//   1. Read the counts the photometry starts with as pxrIES reads them, and
//      refuse those the text has too few values for, and a photometric type
//      LM-63 does not have. pxrIES refuses them too, but only after it has
//      made room for as many values as the counts say, however many.
//   2. Parse the text with pxrIES, refuse type A photometry, convert type B
//      to type C and unfold the symmetries into the full 0 to 360°, angles in
//      radians (PxrIESFile's process), then integrate its power
//      (pxr_extra_process).
//   3. Check the table: angles finite and ascending within their ranges,
//      one candela per pair of angles, each finite and not negative, and a
//      power above 0.
//   4. Flatten pxrIES's rows, one per horizontal angle, into one array.
// Every exception pxrIES throws is caught and becomes the reason the profile
// is not read.

#include "ies_photometry.h"

#include <pxr/imaging/plugin/hdEmbree/pxrIES/ies.h>
#include <pxr/imaging/plugin/hdEmbree/pxrIES/pxrIES.h>
#include <pxr/pxr.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <expected>
#include <format>
#include <iterator>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "host_copy.h"
#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

namespace {

// Why a profile is not read.
using Failure = std::unexpected<std::string>;

// How far outside its range an angle may be: pxrIES's tolerance.
constexpr core::Radians<float> kAngleTolerance(1e-4F);

// Why a text that does not read as a profile at all is refused.
constexpr std::string_view kNotAProfile = "it is not an IES (LM-63) profile";

// Reads the numbers of a profile one after another, as pxrIES does: with
// strtod and strtol, commas taken as spaces.
class Numbers {
 public:
  // Reads from `offset` of `text`, at most its size.
  Numbers(std::string_view text, std::size_t offset)
      : text_(text), offset_(offset) {
    std::ranges::replace(text_, ',', ' ');
  }

  // The next number, read as a Number, a double or an int64; 0 when there
  // is none.
  template <typename Number>
  Number Next() {
    // SAFETY: offset_ is at most the size of text_, which a NUL ends, and both
    // functions stop at what is no part of a number, so at the NUL at the
    // latest: `end` is within text_.
    UMBRA_UNSAFE_BUFFER_BEGIN
    const char* const from =
        std::next(text_.c_str(), static_cast<std::ptrdiff_t>(offset_));
    char* end = nullptr;
    Number number{};
    if constexpr (std::is_same_v<Number, double>) {
      number = std::strtod(from, &end);
    } else {
      number = std::strtol(from, &end, 10);
    }
    if (end == from) {
      state_ = State::kMissing;
    }
    offset_ += static_cast<std::size_t>(end - from);
    UMBRA_UNSAFE_BUFFER_END
    return number;
  }
  // Skips one character.
  void SkipCharacter() { offset_ = std::min(offset_ + 1, text_.size()); }

  // Whether every number so far was there.
  [[nodiscard]] bool IsWhole() const { return state_ == State::kWhole; }
  // The characters left, which hold at most as many numbers.
  [[nodiscard]] std::int64_t left() const {
    return static_cast<std::int64_t>(text_.size() - offset_);
  }

 private:
  // Whether every number so far was there, or one was missing.
  enum class State : std::uint8_t { kWhole, kMissing };

  // The text, its commas replaced.
  std::string text_;
  // Where the next number is read from.
  std::size_t offset_;
  // See IsWhole().
  State state_ = State::kWhole;
};

// Why a profile whose counts announce more values than it has is refused.
constexpr std::string_view kTooFewValues = "it has fewer values than it counts";

// The numbers of the profile `text` from its photometry on, past its TILT
// line and the TILT data that line may include. Fails with why when it has no
// TILT line, or too few values for its count of TILT angles.
std::expected<Numbers, std::string> NumbersOfPhotometry(std::string_view text) {
  constexpr std::string_view kTilt = "\nTILT=";
  constexpr std::string_view kInclude = "INCLUDE";
  const std::size_t line = text.find(kTilt);
  if (line == std::string_view::npos) {
    return Failure(kNotAProfile);
  }
  const std::size_t value = line + kTilt.size();
  if (!text.substr(value).starts_with(kInclude)) {
    Numbers numbers(text, std::min(text.find('\n', value), text.size()));
    numbers.SkipCharacter();
    return numbers;
  }
  Numbers numbers(text, value + kInclude.size());
  numbers.Next<double>();  // The lamp-to-luminaire geometry.
  // pxrIES doubles the count in an int, and takes a negative one as 0: the
  // profile is read, and its TILT data refused by its own parser.
  const auto angles = numbers.Next<std::int64_t>();
  if (angles < std::numeric_limits<int>::min() / 2 ||
      angles > numbers.left() / 2) {
    return Failure(kTooFewValues);
  }
  for (std::int64_t index = 0; index < 2 * angles; ++index) {
    numbers.Next<double>();
  }
  numbers.SkipCharacter();
  return numbers;
}

// Checks that the profile `text` has a value for each that its counts of
// TILT angles, and of vertical and horizontal angles, announce, and a
// photometric type of LM-63's. Fails with why when it does not.
std::expected<void, std::string> CheckCounts(std::string_view text) {
  auto numbers = NumbersOfPhotometry(text);
  if (!numbers.has_value()) {
    return Failure(std::move(numbers.error()));
  }
  numbers->Next<std::int64_t>();  // The count of lamps.
  numbers->Next<double>();        // The lumens per lamp.
  numbers->Next<double>();        // The candela multiplier.
  const auto vertical = numbers->Next<std::int64_t>();
  const auto horizontal = numbers->Next<std::int64_t>();
  const auto type = numbers->Next<std::int64_t>();
  if (!numbers->IsWhole() || type < 1 || type > 3) {
    return Failure(kNotAProfile);
  }
  // A candela for each pair of angles, and a character or more for each.
  if (vertical < 0 || horizontal < 0 || vertical > numbers->left() ||
      horizontal > numbers->left() / std::max<std::int64_t>(vertical, 1)) {
    return Failure(kTooFewValues);
  }
  return {};
}

// The angles of `values`, in radians as pxrIES gives them.
host::HostBuffer<core::Radians<float>> AnglesOfRadians(
    std::span<const float> values) {
  host::HostBuffer<core::Radians<float>> angles;
  angles.reserve(values.size());
  for (const float value : values) {
    angles.emplace_back(value);
  }
  return angles;
}

// Whether `angles` are finite, do not descend, and are within
// 0 and `limit`, give or take kAngleTolerance: what a lookup by angle into
// the table needs.
bool IsAscendingWithin(std::span<const core::Radians<float>> angles,
                       core::Radians<float> limit) {
  // A NaN is within nothing.
  return !angles.empty() &&
         std::ranges::all_of(angles,
                             [&](core::Radians<float> angle) {
                               return angle >= -kAngleTolerance &&
                                      angle <= limit + kAngleTolerance;
                             }) &&
         std::ranges::is_sorted(angles);
}

// Whether every one of `candelas` is finite and not negative: an
// intensity, in candelas, can be neither.
bool IsIntensityTable(std::span<const float> candelas) {
  return std::ranges::all_of(candelas, [](float candela) {
    return std::isfinite(candela) && candela >= 0.0F;
  });
}

// A profile as pxrIES reads it. It loads as PxrIESFile::load does, except
// for type A photometry, which pxrIES's conversion (process_type_a) reads
// past the end of its angles for.
class Profile final : public pxr::PxrIESFile {
 public:
  // Parses `text` and converts it to type C, its symmetries unfolded, with
  // its power. pxrIES's parse returns false on a malformed file, and its
  // process on a table without angles.
  std::expected<void, std::string> Load(const std::string& text) {
    clear();
    if (auto counts = CheckCounts(text); !counts.has_value()) {
      return counts;
    }
    if (!parse(text)) {
      return Failure(kNotAProfile);
    }
    if (type == TYPE_A) {
      return Failure("its photometry is of type A, which umbra does not read");
    }
    if (!process()) {
      return Failure("it has no angles");
    }
    pxr_extra_process();
    return {};
  }

  // Its table, once loaded, checked: what pxrIES does not check (it
  // forgives files outside the standard) and the devices rely on.
  [[nodiscard]] std::expected<host::IesProfile, std::string> Table() const {
    constexpr core::Radians<float> kHalfTurn(std::numbers::pi_v<float>);
    host::HostBuffer<core::Radians<float>> vertical = AnglesOfRadians(v_angles);
    if (!IsAscendingWithin(vertical, kHalfTurn)) {
      return Failure("its vertical angles do not ascend within 0 and 180");
    }
    host::HostBuffer<core::Radians<float>> horizontal =
        AnglesOfRadians(h_angles);
    if (!IsAscendingWithin(horizontal, 2.0F * kHalfTurn)) {
      return Failure("its horizontal angles do not ascend within 0 and 360");
    }
    host::IesProfile profile{
        .vertical_angles = std::move(vertical),
        .horizontal_angles = std::move(horizontal),
        .candelas = {},
        .power = power(),
        .normalization = host::Normalization::kUnnormalized,
        .tilt = std::nullopt,
    };
    // pxrIES holds one row of vertical angles per horizontal angle; the
    // table keeps that order, flattened.
    profile.candelas.reserve(v_angles.size() * h_angles.size());
    for (const std::vector<float>& row : intensity) {
      profile.candelas.insert(profile.candelas.end(), row.begin(), row.end());
    }
    if (profile.candelas.size() != v_angles.size() * h_angles.size() ||
        !IsIntensityTable(profile.candelas)) {
      return Failure("its intensities are missing, negative or not finite");
    }
    if (!std::isfinite(profile.power) || profile.power <= 0.0F) {
      return Failure("it emits nothing");
    }
    return profile;
  }
};

}  // namespace

std::expected<host::IesProfile, std::string> ParseIesPhotometry(
    const std::string& text) {
  try {
    Profile profile;
    if (auto loaded = profile.Load(text); !loaded.has_value()) {
      return Failure(std::move(loaded.error()));
    }
    return profile.Table();
  } catch (const std::exception& error) {
    // Such as memory that runs out.
    return Failure(std::format("pxrIES cannot read it ({})", error.what()));
  }
}

}  // namespace umbra::delegate::internal
