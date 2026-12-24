// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Parses an IES profile's photometry, and checks it into the table of an
// IesPhotometry (include/umbra/render/frontend/ies/ies_photometry.h).
// src/render/frontend/delegate/ies_profile.h explains what a profile is, its
// type C angles and its power.
//
// OpenUSD has a parser of IES files, pxrIES, and umbra reads the numbers with
// it. pxrIES trusts the file. It makes room for as many values as the file says
// it has, and accepts numbers that no lamp can have. So this file checks the
// text before pxrIES reads it, and the numbers after:
//
// 1. Read the counts that start the photometry, as pxrIES reads them. Refuse
//    counts that the text has too few values for. A file of a few lines may
//    claim two billion angles, and pxrIES would make room for them before it
//    finds that they are missing. Refuse also a photometric type that LM-63
//    does not have.
// 2. Parse the text with pxrIES, and refuse photometry of type A. pxrIES then
//    converts it:
//    a. Its process turns degrees into radians. For type C, it fills in the
//       horizontal angles that the file leaves out by symmetry, up to the full
//       turn. It converts type B to type C by swapping the two angles, which
//       gives horizontal angles from 0 to 180° only.
//    b. Its pxr_extra_process computes the power.
// 3. Check the table:
//    a. the angles are finite and ascend within their ranges;
//    b. there is one candela for each pair of angles, finite and not
//       negative;
//    c. the power is finite and above 0.
// 4. Put pxrIES's rows, one per horizontal angle, one after another in one
//    array.
//
// pxrIES may throw, and umbra reports failures as values
// (include/umbra/base/core/error.h). So the parse catches every exception, and
// makes it the reason the profile is not read.

#include "umbra/render/frontend/ies/ies_photometry.h"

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
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::render::frontend::ies {

namespace pxr = PXR_NS;

namespace {

// The reason a profile is not read.
using Failure = std::unexpected<std::string>;

// How far outside its range an angle may lie, in radians. Angles in degrees do
// not turn into radians exactly, so 180° may come out just above π.
constexpr base::quantity::Radians<float> kAngleTolerance(1e-4F);

// The reason for refusing a text that does not read as a profile at all.
constexpr std::string_view kNotAProfile = "it is not an IES (LM-63) profile";

// Reads the numbers of a profile one after another, with strtod and strtol. It
// takes commas as spaces. pxrIES reads in the same way, so the two find the
// same number at the same place, and what is checked here is what pxrIES reads.
class Numbers {
 public:
  // Starts reading at `offset` of `text`. `offset` is at most the size of
  // `text`.
  Numbers(std::string_view text, std::size_t offset)
      : text_(text), offset_(offset) {
    std::ranges::replace(text_, ',', ' ');
  }

  // Reads the next number as a Number, a double or an int64. Returns 0
  // when there is none, and marks the numbers as not whole.
  template <typename Number>
  Number Next() {
    // SAFETY: offset_ is at most the size of text_, and a NUL ends text_.
    // strtod and strtol stop at the first character that is no part of a
    // number, so at the NUL at the latest. So `end` lies within text_.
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

  // Whether every number read so far was there.
  [[nodiscard]] bool IsWhole() const { return state_ == State::kWhole; }
  // The count of characters left. A number takes one character or more, so
  // they hold at most as many numbers.
  [[nodiscard]] std::int64_t left() const {
    return static_cast<std::int64_t>(text_.size() - offset_);
  }

 private:
  // Whether every number read so far was there, or one was missing.
  enum class State : std::uint8_t { kWhole, kMissing };

  // The text, with its commas replaced by spaces.
  std::string text_;
  // The offset into text_ of the next number.
  std::size_t offset_;
  // See IsWhole().
  State state_ = State::kWhole;
};

// The reason for refusing a profile whose counts announce more values than
// it has.
constexpr std::string_view kTooFewValues = "it has fewer values than it counts";

// Returns a reader of the numbers of the profile `text` that starts at its
// photometry. The photometry follows the TILT line, and the TILT data when the
// line includes it (include/umbra/render/frontend/ies/ies_tilt.h). Fails with
// the reason when the text has no TILT line, or too few values for its count of
// TILT angles.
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
  // Each angle has a factor, so twice the count of values follow. pxrIES
  // doubles the count in an int, which must not overflow. It takes a negative
  // count as 0. The photometry then still reads, and only the TILT parser
  // refuses its data.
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

// Checks the counts and the photometric type of the profile `text`, before
// pxrIES makes room for as many values as the counts say:
// - The text is long enough to hold the TILT angles, the vertical angles, the
//   horizontal angles and the candelas that it counts.
// - The photometric type is one of LM-63's: 1 for type C, 2 for type B and 3
//   for type A.
// Fails with the reason when either does not hold.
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
  // The text needs a candela for each pair of angles, and a character or
  // more for each candela. The division asks whether vertical · horizontal is
  // more than the characters left, without a product that may overflow.
  if (vertical < 0 || horizontal < 0 || vertical > numbers->left() ||
      horizontal > numbers->left() / std::max<std::int64_t>(vertical, 1)) {
    return Failure(kTooFewValues);
  }
  return {};
}

// Converts `values`, angles in radians as pxrIES gives them, into typed
// angles.
std::vector<base::quantity::Radians<float>> AnglesOfRadians(
    std::span<const float> values) {
  std::vector<base::quantity::Radians<float>> angles;
  angles.reserve(values.size());
  for (const float value : values) {
    angles.emplace_back(value);
  }
  return angles;
}

// Converts `rows`, intensities in candelas as pxrIES gives them, into typed
// intensities. Each row holds the intensities of one horizontal angle, one per
// vertical angle. The result holds the rows one after another.
std::vector<base::quantity::Candelas<float>> CandelasOfRows(
    std::span<const std::vector<float>> rows) {
  std::vector<base::quantity::Candelas<float>> candelas;
  for (const std::vector<float>& row : rows) {
    candelas.reserve(candelas.size() + row.size());
    for (const float value : row) {
      candelas.emplace_back(value);
    }
  }
  return candelas;
}

// Whether `angles` are finite, do not descend, and lie within 0 and `limit`,
// give or take kAngleTolerance. All three let a direction be looked up between
// two angles of the table. An empty list fails.
bool IsAscendingWithin(std::span<const base::quantity::Radians<float>> angles,
                       base::quantity::Radians<float> limit) {
  // Every comparison with a NaN is false, so the range refuses a NaN too.
  return !angles.empty() &&
         std::ranges::all_of(angles,
                             [&](base::quantity::Radians<float> angle) {
                               return angle >= -kAngleTolerance &&
                                      angle <= limit + kAngleTolerance;
                             }) &&
         std::ranges::is_sorted(angles);
}

// Whether every one of `candelas` is finite and not negative. No lamp sends an
// infinite amount of light, or less than none.
bool IsIntensityTable(
    std::span<const base::quantity::Candelas<float>> candelas) {
  return std::ranges::all_of(
      candelas, [](base::quantity::Candelas<float> candela) {
        return std::isfinite(candela.Value()) &&
               candela >= base::quantity::Candelas<float>();
      });
}

// A profile as pxrIES reads it. It loads as PxrIESFile::load does, with two
// differences: it checks the counts first, and it refuses type A photometry.
// pxrIES's conversion of type A (process_type_a) reads past the end of its
// angles.
class Profile final : public pxr::PxrIESFile {
 public:
  // Parses `text`, converts it to type C with its symmetries filled in, and
  // computes its power. pxrIES's parse returns false on a file it cannot read,
  // and its process returns false on a table without angles.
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

  // Returns the loaded table, checked. pxrIES also reads files that break the
  // standard, so its table may hold angles out of order or intensities below 0.
  [[nodiscard]] std::expected<IesPhotometry, std::string> Table() const {
    constexpr base::quantity::Radians<float> kHalfTurn(
        std::numbers::pi_v<float>);
    std::vector<base::quantity::Radians<float>> vertical =
        AnglesOfRadians(v_angles);
    if (!IsAscendingWithin(vertical, kHalfTurn)) {
      return Failure("its vertical angles do not ascend within 0 and 180");
    }
    std::vector<base::quantity::Radians<float>> horizontal =
        AnglesOfRadians(h_angles);
    if (!IsAscendingWithin(horizontal, 2.0F * kHalfTurn)) {
      return Failure("its horizontal angles do not ascend within 0 and 360");
    }
    IesPhotometry photometry{
        .vertical_angles = std::move(vertical),
        .horizontal_angles = std::move(horizontal),
        .candelas = CandelasOfRows(intensity),
        // pxrIES gives the power in candelas. Here it becomes typed.
        .power = base::quantity::Candelas<float>(power()),
    };
    if (photometry.candelas.size() != v_angles.size() * h_angles.size() ||
        !IsIntensityTable(photometry.candelas)) {
      return Failure("its intensities are missing, negative or not finite");
    }
    if (!std::isfinite(photometry.power.Value()) ||
        photometry.power <= base::quantity::Candelas<float>()) {
      return Failure("it emits nothing");
    }
    return photometry;
  }
};

}  // namespace

std::expected<IesPhotometry, std::string> ParseIesPhotometry(
    const std::string& text) {
  try {
    Profile profile;
    if (auto loaded = profile.Load(text); !loaded.has_value()) {
      return Failure(std::move(loaded.error()));
    }
    return profile.Table();
  } catch (const std::exception& error) {
    // Such as an exception for memory that runs out.
    return Failure(std::format("pxrIES cannot read it ({})", error.what()));
  }
}

}  // namespace umbra::render::frontend::ies
