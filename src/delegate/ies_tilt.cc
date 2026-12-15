// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The parse of TILT data, the inclination of a light and its tilt factor.
// What TILT data and the tilt factor are is explained in
// src/delegate/ies_tilt.h.
//
// How TILT data is read:
//   1. Find the profile's TILT line, "TILT=" at the start of a line.
//   2. If INCLUDE follows the equals sign at once, the data follows it in
//      the profile, and the photometry may follow the data. Otherwise the
//      rest of the line, trimmed, is NONE or the name of a TILT file, which
//      holds the data alone.
//   3. Read the data as values separated by white space or commas: the
//      geometry (an integer from 1 to 3), the count (an unsigned integer
//      above 0), then count angles and count factors. A TILT file must end
//      there.
//   4. Convert the angles, in degrees in the file, into radians, and check
//      that they strictly ascend within 0 and π and that the factors are
//      finite and not negative.
// How a tilt factor is found:
//   1. Transform the nadir (0, 0, −1) by the light-to-world matrix as a
//      direction, so its translation drops out and its scale is divided
//      away below.
//   2. The inclination is α = acos(n · d / |n|), with n the nadir in world
//      space and d the stage's down direction.
//   3. Find the first tilt angle above α by binary search, and interpolate
//      the factors of the two angles around it linearly, holding the first
//      or the last factor outside them.

#include "ies_tilt.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include "umbra/core/quantity.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/trigonometry.h"
#include "umbra/math/values.h"

namespace umbra::delegate::internal {
namespace {

// Why TILT data is not read.
using Failure = std::unexpected<std::string>;

// The characters that separate the values of a profile.
constexpr std::string_view kSeparators = " \t\r\n\f\v,";
// The white space around the value of a profile's TILT line.
constexpr std::string_view kWhiteSpace = " \t\r\n\f\v";

// The most values reserved ahead for a count, whatever the count: the
// count comes from the file, and a false one must not reserve gigabytes
// before the values run out.
constexpr std::size_t kMaxReserved = 4096;

// `text` without the white space around it; empty when it is all white
// space.
std::string_view Trimmed(std::string_view text) {
  const std::size_t first = text.find_first_not_of(kWhiteSpace);
  if (first == std::string_view::npos) {
    return {};
  }
  const std::size_t last = text.find_last_not_of(kWhiteSpace);
  return text.substr(first, last - first + 1);
}

// Reads the values of TILT data one after another.
class Values {
 public:
  // Reads from the start of `text`, which must outlive it.
  explicit Values(std::string_view text) : rest_(text) {}

  // The next value, of type T, none when there is none left, or why it is
  // not a number of that type, which names it as `what`.
  template <typename T>
  std::expected<std::optional<T>, std::string> Next(
      std::string_view what = "a TILT value") {
    const std::string_view token = NextToken();
    if (token.empty()) {
      return std::nullopt;
    }
    // from_chars takes no plus sign.
    const std::string_view digits =
        token.starts_with('+') ? token.substr(1) : token;
    T value{};
    const char* const last = std::to_address(digits.end());
    const auto [end, error] =
        std::from_chars(std::to_address(digits.begin()), last, value);
    if (error != std::errc() || end != last) {
      return Failure(
          std::format("{}, '{}', is not {}", what, token,
                      std::is_integral_v<T> ? "an integer" : "a number"));
    }
    return value;
  }

  // Whether no value is left: only separators remain.
  [[nodiscard]] bool IsAtEnd() const {
    return rest_.find_first_not_of(kSeparators) == std::string_view::npos;
  }

 private:
  // The next run of characters between separators, empty when none is
  // left; consumes it.
  std::string_view NextToken() {
    const std::size_t first = rest_.find_first_not_of(kSeparators);
    if (first == std::string_view::npos) {
      rest_ = {};
      return {};
    }
    rest_.remove_prefix(first);
    const std::size_t last =
        std::min(rest_.find_first_of(kSeparators), rest_.size());
    const std::string_view token = rest_.substr(0, last);
    rest_.remove_prefix(last);
    return token;
  }

  // What is left to read.
  std::string_view rest_;
};

// Whether `value` is an integer within `low` and `high`: the geometry is
// read as a number, so that "2.0" is 2 and "2.5" is refused.
bool IsIntegerWithin(double value, double low, double high) {
  return value >= low && value <= high && std::trunc(value) == value;
}

// The next `count` values of `reader`, as floats. Fails with why when one
// is not a number or fewer than `count` are left.
std::expected<std::vector<float>, std::string> ReadValues(Values& reader,
                                                          std::size_t count) {
  std::vector<float> values;
  values.reserve(std::min(count, kMaxReserved));
  for (std::size_t index = 0; index < count; ++index) {
    auto value = reader.Next<double>();
    if (!value.has_value()) {
      return Failure(std::move(value.error()));
    }
    if (!value->has_value()) {
      return Failure(std::format(
          "the TILT count, {}, is more than the values that follow it", count));
    }
    values.push_back(static_cast<float>(**value));
  }
  return values;
}

// The angles of `values`, in degrees as every IES file gives them.
std::vector<core::Radians<double>> AnglesOfDegrees(
    const std::vector<float>& values) {
  std::vector<core::Radians<double>> angles;
  angles.reserve(values.size());
  for (const float value : values) {
    angles.push_back(
        core::ToRadians(core::Degrees<double>(core::Degrees<float>(value))));
  }
  return angles;
}

// Checks the angles and factors of `tilt`: the angles strictly ascend
// within 0 and π, which the binary search of IesTiltFactor and
// its interpolation need, and the factors are finite and not negative, as
// a scale of emission must be.
std::expected<void, std::string> CheckTable(const IesTilt& tilt) {
  // A NaN is within nothing.
  const bool within =
      std::ranges::all_of(tilt.angles, [](core::Radians<double> angle) {
        return angle >= core::Radians<double>() &&
               angle <= core::Radians<double>(std::numbers::pi);
      });
  if (!within ||
      std::ranges::adjacent_find(tilt.angles, std::ranges::greater_equal{}) !=
          tilt.angles.end()) {
    return Failure("the tilt angles do not ascend within 0 and 180");
  }
  if (!std::ranges::all_of(tilt.factors, [](float factor) {
        return std::isfinite(factor) && factor >= 0.0F;
      })) {
    return Failure("the tilt factors are negative or not finite");
  }
  return {};
}

// Whether values may follow the TILT data: kPhotometry for included data,
// which the profile's photometry follows; kNothing for a TILT file, which
// must end with it.
enum class Rest : std::uint8_t { kPhotometry, kNothing };

// The lamp-to-luminaire geometry and the count of tilt angles that start
// TILT data.
struct Header {
  // See IesTilt::geometry.
  std::uint8_t geometry = 1;
  // How many tilt angles follow, and as many factors after them; above 0.
  std::size_t count = 0;
};

// The geometry and the count that `reader` starts with, checked: the
// geometry 1, 2 or 3, the count an unsigned integer above 0.
std::expected<Header, std::string> ReadHeader(Values& reader) {
  auto geometry = reader.Next<double>();
  if (!geometry.has_value()) {
    return Failure(std::move(geometry.error()));
  }
  if (!geometry->has_value()) {
    return Failure("the TILT data is empty");
  }
  if (!IsIntegerWithin(**geometry, 1.0, 3.0)) {
    return Failure(std::format(
        "the lamp-to-luminaire geometry, {}, is not 1, 2 or 3", **geometry));
  }
  // pxrIES reads the count as an integer. It is read unsigned, so that a
  // sign makes it fail.
  auto count = reader.Next<std::uint64_t>("the TILT count");
  if (!count.has_value()) {
    return Failure(std::move(count.error()));
  }
  if (!count->has_value() || **count == 0) {
    return Failure("the TILT count is missing or 0");
  }
  return Header{
      .geometry = static_cast<std::uint8_t>(**geometry),
      .count = static_cast<std::size_t>(**count),
  };
}

// The TILT data at the start of `text`, checked; `rest` says whether
// values may follow it.
std::expected<IesTilt, std::string> ParseData(std::string_view text,
                                              Rest rest) {
  Values reader(text);
  const auto header = ReadHeader(reader);
  if (!header.has_value()) {
    return Failure(header.error());
  }
  auto angles = ReadValues(reader, header->count);
  if (!angles.has_value()) {
    return Failure(std::move(angles.error()));
  }
  auto factors = ReadValues(reader, header->count);
  if (!factors.has_value()) {
    return Failure(std::move(factors.error()));
  }
  if (rest == Rest::kNothing && !reader.IsAtEnd()) {
    return Failure(std::format(
        "the TILT count, {}, is less than the values that follow it",
        header->count));
  }
  IesTilt tilt{
      .geometry = header->geometry,
      .angles = AnglesOfDegrees(*angles),
      .factors = std::move(*factors),
  };
  if (auto checked = CheckTable(tilt); !checked.has_value()) {
    return Failure(std::move(checked.error()));
  }
  return tilt;
}

}  // namespace

std::expected<IesTiltLine, std::string> ParseIesTiltLine(
    std::string_view text) {
  constexpr std::string_view kTilt = "\nTILT=";
  const std::size_t found = text.find(kTilt);
  if (found == std::string_view::npos) {
    return Failure("it has no TILT line");
  }
  // The newline before TILT= anchors it at the start of a line, where
  // LM-63 puts it, after the keyword lines.
  const std::string_view rest = text.substr(found + kTilt.size());
  // pxrIES reads the photometry after included data only when INCLUDE
  // follows the equals sign at once, and right after it.
  constexpr std::string_view kInclude = "INCLUDE";
  if (rest.starts_with(kInclude)) {
    return ParseData(rest.substr(kInclude.size()), Rest::kPhotometry);
  }
  const std::string_view value =
      Trimmed(rest.substr(0, std::min(rest.find('\n'), rest.size())));
  if (value == "NONE") {
    return IesTiltNone{};
  }
  if (value.empty()) {
    return Failure("the TILT line names no file");
  }
  return IesTiltFile{.name = std::string(value)};
}

std::expected<IesTilt, std::string> ParseIesTiltFile(std::string_view text) {
  return ParseData(text, Rest::kNothing);
}

core::Radians<double> IesInclination(
    const math::Transformd<math::Light, math::World>& light_to_world,
    UpAxis up_axis) {
  // The nadir, -Z, a vector: the translation does not move it.
  const math::Vectord<math::World> nadir =
      light_to_world(math::Vectord<math::Light>(0.0, 0.0, -1.0));
  const double length = Length(nadir);
  if (!(length > 0.0)) {
    return {};
  }
  // The nadir's component along the down direction.
  const double down = -(up_axis == UpAxis::kY ? nadir.y() : nadir.z());
  // Clamped, since rounding may push the cosine just beyond ±1, where acos
  // is NaN.
  const double cosine = std::clamp(down / length, -1.0, 1.0);
  return math::Acos(cosine);
}

float IesTiltFactor(const IesTilt& tilt, core::Radians<double> inclination) {
  // The first tilt angle strictly above the inclination: the inclination
  // lies between it and the one before.
  const auto after = std::ranges::upper_bound(tilt.angles, inclination);
  const auto next =
      static_cast<std::size_t>(std::distance(tilt.angles.begin(), after));
  if (next == 0) {
    return tilt.factors.front();
  }
  if (next == tilt.angles.size()) {
    return tilt.factors.back();
  }
  const core::Radians<double> start = tilt.angles.at(next - 1);
  const core::Radians<double> end = tilt.angles.at(next);
  const double weight = (inclination - start) / (end - start);
  return static_cast<float>(
      std::lerp(static_cast<double>(tilt.factors.at(next - 1)),
                static_cast<double>(tilt.factors.at(next)), weight));
}

}  // namespace umbra::delegate::internal
