// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The fuzz target of the parse of an IES profile's photometry
// (src/delegate/ies_photometry.h), through OpenUSD's pxrIES. Its input is
// the text of an IES file, which comes with a scene's assets, from anyone.
// See fuzz/fuzz.h for fuzzing.
//
// On any text, ParseIesPhotometry gives a profile or fails with why; a
// profile it gives is what a light's lookup by angle needs: its angles
// ascend within their ranges, it has one candela, finite and not negative,
// for each pair of angles, its power is above 0, and it holds no TILT data,
// which another parser reads.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <string>
#include <string_view>

#include "fuzz.h"
#include "host_copy.h"
#include "ies_photometry.h"
#include "umbra/core/quantity.h"

namespace umbra::fuzz {
namespace {

using core::Radians;
using delegate::internal::host::IesProfile;

// How far outside its range an angle may be, as the parser allows.
constexpr Radians<float> kTolerance(1e-4F);

// Whether `angles` hold one angle or more, ascending within 0 and `limit`.
bool IsAscendingWithin(std::span<const Radians<float>> angles,
                       Radians<float> limit) {
  return !angles.empty() && std::ranges::is_sorted(angles) &&
         angles.front() >= -kTolerance && angles.back() <= limit + kTolerance;
}

// Checks `profile`, parsed from an input, against the parser's contract.
void CheckProfile(const IesProfile& profile) {
  constexpr Radians<float> kHalfTurn(std::numbers::pi_v<float>);
  Require(IsAscendingWithin(profile.vertical_angles, kHalfTurn),
          "a profile's vertical angles ascend within 0 and 180 degrees");
  Require(IsAscendingWithin(profile.horizontal_angles, 2.0F * kHalfTurn),
          "a profile's horizontal angles ascend within 0 and 360 degrees");
  Require(profile.candelas.size() ==
              profile.vertical_angles.size() * profile.horizontal_angles.size(),
          "a profile has a candela for each pair of angles");
  Require(std::ranges::all_of(profile.candelas,
                              [](float candela) {
                                return std::isfinite(candela) &&
                                       candela >= 0.0F;
                              }),
          "a profile's candelas are finite and not negative");
  Require(std::isfinite(profile.power) && profile.power > 0.0F,
          "a profile's power is finite and above 0");
  Require(!profile.tilt.has_value(),
          "a profile's photometry holds no TILT data");
}

}  // namespace
}  // namespace umbra::fuzz

// The entry point libFuzzer calls with each input, `size` bytes at `data`.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  const std::string text(umbra::fuzz::InputText(data, size));
  const auto profile = umbra::delegate::internal::ParseIesPhotometry(text);
  if (!profile.has_value()) {
    umbra::fuzz::Require(!profile.error().empty(),
                         "a text that is no profile fails with why");
    return 0;
  }
  umbra::fuzz::CheckProfile(*profile);
  return 0;
}
