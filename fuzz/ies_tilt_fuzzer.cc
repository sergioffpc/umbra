// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The fuzz target of the two parsers of an IES profile's TILT data
// (include/umbra/render/frontend/ies/ies_tilt.h). One parser reads the TILT
// line of a profile, with the data that it includes. The other reads a TILT
// file. The input is the text of either file. Such a file comes with a scene's
// assets, from anyone. See fuzz/fuzz.h for fuzzing.
//
// The contract. On any text, each parser gives what it reads, or fails and
// says why. The TILT data that either parser gives is a table to look the
// tilt factor up in:
//
// - Its geometry is 1, 2 or 3.
// - Its angles strictly ascend within 0 and 180 degrees.
// - Each angle has a factor, finite and not negative.
// - The tilt factor at each of its angles is that angle's factor.
//
// The name of a TILT file is one line, not empty, with no white space around
// it.
//
// 1. Parse the input as a profile, and check what its TILT line says.
// 2. Parse the same input as a TILT file, and check its data.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <numbers>
#include <string_view>
#include <variant>

#include "fuzz.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/frontend/ies/ies_tilt.h"

namespace umbra::fuzz {
namespace {

using base::quantity::Radians;
using render::frontend::ies::IesTilt;
using render::frontend::ies::IesTiltFile;
using render::frontend::ies::IesTiltLine;
using render::frontend::ies::LampGeometry;

// Checks `tilt`, parsed from an input, against the parsers' contract.
void CheckTilt(const IesTilt& tilt) {
  Require(tilt.geometry >= LampGeometry::kVertical &&
              tilt.geometry <= LampGeometry::kHorizontalAcrossAxis,
          "a lamp-to-luminaire geometry is 1, 2 or 3");
  Require(!tilt.angles.empty() && tilt.angles.size() == tilt.factors.size(),
          "TILT data has a factor for each of its angles");
  Require(std::ranges::adjacent_find(
              tilt.angles, std::ranges::greater_equal{}) == tilt.angles.end() &&
              tilt.angles.front() >= Radians<double>() &&
              tilt.angles.back() <= Radians<double>(std::numbers::pi),
          "tilt angles strictly ascend within 0 and 180 degrees");
  for (std::size_t index = 0; index < tilt.angles.size(); ++index) {
    const float factor = tilt.factors.at(index);
    Require(std::isfinite(factor) && factor >= 0.0F,
            "a tilt factor is finite and not negative");
    Require(render::frontend::ies::IesTiltFactor(tilt, tilt.angles.at(index)) ==
                factor,
            "the tilt factor at a tilt angle is that angle's");
  }
}

// Checks `line`, which is what the TILT line of an input says.
void CheckLine(const IesTiltLine& line) {
  if (const auto* const tilt = std::get_if<IesTilt>(&line)) {
    CheckTilt(*tilt);
  } else if (const auto* const file = std::get_if<IesTiltFile>(&line)) {
    constexpr std::string_view kWhiteSpace = " \t\r\n\f\v";
    Require(!file->name.empty() && !file->name.contains('\n') &&
                !kWhiteSpace.contains(file->name.front()) &&
                !kWhiteSpace.contains(file->name.back()),
            "a TILT file's name is one line, trimmed");
  }
}

}  // namespace
}  // namespace umbra::fuzz

// The entry point that libFuzzer calls with each input, `size` bytes at
// `data`.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  const std::string_view text = umbra::fuzz::InputText(data, size);
  const auto line = umbra::render::frontend::ies::ParseIesTiltLine(text);
  if (line.has_value()) {
    umbra::fuzz::CheckLine(*line);
  } else {
    umbra::fuzz::Require(!line.error().empty(),
                         "a TILT line that does not parse fails with why");
  }
  const auto tilt = umbra::render::frontend::ies::ParseIesTiltFile(text);
  if (tilt.has_value()) {
    umbra::fuzz::CheckTilt(*tilt);
  } else {
    umbra::fuzz::Require(!tilt.error().empty(),
                         "a TILT file that does not parse fails with why");
  }
  return 0;
}
