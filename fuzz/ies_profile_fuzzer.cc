// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The fuzz target of the parse of an IES profile's photometry
// (include/umbra/render/frontend/ies/ies_photometry.h), through OpenUSD's
// pxrIES. The input is the text of an IES file. Such a file comes with a
// scene's assets, from anyone. See fuzz/fuzz.h for fuzzing.
//
// The contract. On any text, ParseIesPhotometry gives a photometry, or
// fails and says why. A photometry that it gives is what a light's lookup
// by angle needs:
//
// - Its angles ascend within their ranges.
// - It has one candela value for each pair of angles, finite and not
//   negative.
// - Its power is above 0.
//
// A photometry has no member for TILT data. Another parser reads that.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <string>
#include <string_view>

#include "fuzz.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/frontend/ies/ies_photometry.h"

namespace umbra::fuzz {
namespace {

using base::quantity::Candelas;
using base::quantity::Radians;
using render::frontend::ies::IesPhotometry;

// How far outside its range an angle may be. The parser allows this much.
constexpr Radians<float> kTolerance(1e-4F);

// Whether `angles` hold one angle or more, ascending within 0 and `limit`.
bool IsAscendingWithin(std::span<const Radians<float>> angles,
                       Radians<float> limit) {
  return !angles.empty() && std::ranges::is_sorted(angles) &&
         angles.front() >= -kTolerance && angles.back() <= limit + kTolerance;
}

// Checks `photometry`, parsed from an input, against the parser's contract.
void CheckPhotometry(const IesPhotometry& photometry) {
  constexpr Radians<float> kHalfTurn(std::numbers::pi_v<float>);
  Require(IsAscendingWithin(photometry.vertical_angles, kHalfTurn),
          "a profile's vertical angles ascend within 0 and 180 degrees");
  Require(IsAscendingWithin(photometry.horizontal_angles, 2.0F * kHalfTurn),
          "a profile's horizontal angles ascend within 0 and 360 degrees");
  Require(photometry.candelas.size() == photometry.vertical_angles.size() *
                                            photometry.horizontal_angles.size(),
          "a profile has a candela for each pair of angles");
  Require(std::ranges::all_of(photometry.candelas,
                              [](Candelas<float> candela) {
                                return std::isfinite(candela.Value()) &&
                                       candela >= Candelas<float>();
                              }),
          "a profile's candelas are finite and not negative");
  Require(std::isfinite(photometry.power.Value()) &&
              photometry.power > Candelas<float>(),
          "a profile's power is finite and above 0");
}

}  // namespace
}  // namespace umbra::fuzz

// The entry point that libFuzzer calls with each input, `size` bytes at
// `data`.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  const std::string text(umbra::fuzz::InputText(data, size));
  const auto photometry =
      umbra::render::frontend::ies::ParseIesPhotometry(text);
  if (!photometry.has_value()) {
    umbra::fuzz::Require(!photometry.error().empty(),
                         "a text that is no profile fails with why");
    return 0;
  }
  umbra::fuzz::CheckPhotometry(*photometry);
  return 0;
}
