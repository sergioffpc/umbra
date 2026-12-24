// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Parses TILT data, and computes a light's inclination and its tilt factor.
// include/umbra/render/frontend/ies/ies_tilt.h explains all three.
//
// How TILT data is read:
//
// 1. Find the profile's TILT line: "TILT=" at the start of a line.
// 2. Read what follows the equals sign:
//    a. INCLUDE, with nothing before it: the data follows in the profile.
//       The profile's photometry comes after the data, and is left alone.
//    b. Anything else: the rest of the line, without the white space around
//       it, is NONE or the name of a TILT file. The caller reads that file, and
//       gives its text to ParseIesTiltFile.
// 3. Read the data as values that white space or commas separate:
//    a. the geometry, a whole number from 1 to 3;
//    b. the count, an unsigned integer above 0;
//    c. as many angles as the count, then as many factors.
//    A TILT file must end there.
// 4. Convert the angles from the file's degrees into radians. Check that
//    the angles strictly ascend within 0 and π, and that the factors are
//    finite and not negative.
//
// How the inclination is found:
//
// 1. Start from the nadir in the light's own space, the vector (0, 0, −1).
//    Carry it into world space with the light's transform. A vector says a
//    way and a length, and no place, so where the light stands drops out
//    (include/umbra/base/math/transform.h).
// 2. Take how far that vector reaches down: its y or its z, whichever is the
//    stage's up axis, with the sign turned.
// 3. Divide it by the vector's length, which a scaled light changes. The result
//    is the cosine of the angle between the vector and straight down
//    (include/umbra/base/math/direction.h). It is 1 for a light that aims down,
//    0 for one that aims level, and −1 for one that aims up.
// 4. The angle with that cosine is the inclination. With n the nadir in world
//    space, n_up its number along the up axis and |n| its length:
//
//      α = acos(−n_up / |n|)
//
// How the tilt factor is found:
//
// 1. Find the first tilt angle above the inclination α, by binary search. The
//    angle before it is at or below α.
// 2. When there is no angle before, the factor is the first one. When there is
//    none after, it is the last one.
// 3. Otherwise α lies between two angles, α₀ and α₁, with the factors F₀ and
//    F₁. Find how far α is on the way from α₀ to α₁, from 0 to 1. Go as far on
//    the way from F₀ to F₁:
//
//      F = F₀ + (F₁ − F₀) · (α − α₀) / (α₁ − α₀)
//
//    For example, 45° is halfway from 0° to 90°. When those have the factors
//    1.0 and 0.6, the factor at 45° is 0.8.

#include "umbra/render/frontend/ies/ies_tilt.h"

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

#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::render::frontend::ies {
namespace {

// The reason TILT data is not read.
using Failure = std::unexpected<std::string>;

// The characters that separate the values of a profile.
constexpr std::string_view kSeparators = " \t\r\n\f\v,";
// The white space around the value of a profile's TILT line.
constexpr std::string_view kWhiteSpace = " \t\r\n\f\v";

// The most values reserved ahead for a count, whatever the count. The count
// comes from the file, and a false count must not reserve gigabytes before
// the values run out.
constexpr std::size_t kMaxReserved = 4096;

// Returns `text` without the white space around it. Returns empty when
// `text` is all white space.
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
  // Starts reading at the start of `text`. `text` must outlive the reader.
  explicit Values(std::string_view text) : rest_(text) {}

  // Reads the next value as a T. Returns none when no value is left. Fails
  // when the value is not a number of type T, with a reason that names it
  // as `what`.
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
  // Consumes and returns the next run of characters between separators.
  // Returns empty when none is left.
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

// Whether `value` is a whole number within `low` and `high`. The geometry is
// read as a double, so a file's "2.0" is 2, and "2.5" is refused.
bool IsIntegerWithin(double value, double low, double high) {
  return value >= low && value <= high && std::trunc(value) == value;
}

// Reads the next `count` values of `reader` as floats. Fails with the reason
// when a value is not a number, or fewer than `count` are left.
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

// Converts `values`, angles in degrees as every IES file gives them, into
// radians.
std::vector<base::quantity::Radians<double>> AnglesOfDegrees(
    const std::vector<float>& values) {
  std::vector<base::quantity::Radians<double>> angles;
  angles.reserve(values.size());
  for (const float value : values) {
    angles.push_back(base::quantity::ToRadians(base::quantity::Degrees<double>(
        base::quantity::Degrees<float>(value))));
  }
  return angles;
}

// Checks the angles and factors of `tilt`:
// - the angles strictly ascend within 0 and π. IesTiltFactor searches them in
//   order, and divides by the step between two of them, which must not be 0;
// - the factors are finite and not negative, since they multiply a lamp's
//   light, which is never less than none.
std::expected<void, std::string> CheckTable(const IesTilt& tilt) {
  // Every comparison with a NaN is false, so the range refuses a NaN too.
  const bool within = std::ranges::all_of(
      tilt.angles, [](base::quantity::Radians<double> angle) {
        return angle >= base::quantity::Radians<double>() &&
               angle <= base::quantity::Radians<double>(std::numbers::pi);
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

// Whether values may follow the TILT data. kPhotometry is for included data,
// which the profile's photometry follows. kNothing is for a TILT file, which
// must end with the data.
enum class Rest : std::uint8_t { kPhotometry, kNothing };

// The lamp-to-luminaire geometry and the count of tilt angles that start
// TILT data.
struct Header {
  // See IesTilt::geometry.
  LampGeometry geometry = LampGeometry::kVertical;
  // How many tilt angles follow, with as many factors after them. Above 0.
  std::size_t count = 0;
};

// Reads the geometry and the count that `reader` starts with, and checks
// them. The geometry is 1, 2 or 3, and the count an unsigned integer above
// 0.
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
  // pxrIES reads the count as an integer. This read is unsigned, so a sign
  // makes it fail.
  auto count = reader.Next<std::uint64_t>("the TILT count");
  if (!count.has_value()) {
    return Failure(std::move(count.error()));
  }
  if (!count->has_value() || **count == 0) {
    return Failure("the TILT count is missing or 0");
  }
  return Header{
      .geometry =
          static_cast<LampGeometry>(static_cast<std::uint8_t>(**geometry)),
      .count = static_cast<std::size_t>(**count),
  };
}

// Parses and checks the TILT data at the start of `text`. `rest` says
// whether values may follow the data.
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
  // The newline in kTilt makes sure that TILT= starts a line. LM-63 puts the
  // TILT line after the version and the keyword lines, so a line always comes
  // before it.
  const std::string_view rest = text.substr(found + kTilt.size());
  // pxrIES reads the photometry after included data only when INCLUDE
  // follows the equals sign at once. So the parse asks the same.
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

base::quantity::Radians<double> IesInclination(
    const base::math::Transformd<base::math::Light, base::math::World>&
        light_to_world,
    UpAxis up_axis) {
  // The nadir, −Z, is a vector, so the light's position does not change it.
  const base::math::Vectord<base::math::World> nadir =
      light_to_world(base::math::Vectord<base::math::Light>(0.0, 0.0, -1.0));
  const double length = Length(nadir);
  if (!(length > 0.0)) {
    return {};
  }
  // How far the nadir reaches down: its number along the up axis, negated.
  const double down = -(up_axis == UpAxis::kY ? nadir.y() : nadir.z());
  // Rounding may push the cosine just beyond 1 or −1. No angle has such a
  // cosine, and acos gives a NaN. The clamp keeps it within [−1, 1].
  const double cosine = std::clamp(down / length, -1.0, 1.0);
  return base::math::Acos(cosine);
}

float IesTiltFactor(const IesTilt& tilt,
                    base::quantity::Radians<double> inclination) {
  // Finds the first tilt angle strictly above the inclination. The
  // inclination lies between that angle and the one before.
  const auto after = std::ranges::upper_bound(tilt.angles, inclination);
  const auto next =
      static_cast<std::size_t>(std::distance(tilt.angles.begin(), after));
  if (next == 0) {
    return tilt.factors.front();
  }
  if (next == tilt.angles.size()) {
    return tilt.factors.back();
  }
  const base::quantity::Radians<double> start = tilt.angles.at(next - 1);
  const base::quantity::Radians<double> end = tilt.angles.at(next);
  // How far the inclination is on the way from start to end, from 0 to 1.
  const double weight = (inclination - start) / (end - start);
  return static_cast<float>(
      std::lerp(static_cast<double>(tilt.factors.at(next - 1)),
                static_cast<double>(tilt.factors.at(next)), weight));
}

}  // namespace umbra::render::frontend::ies
