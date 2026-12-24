// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Parses the photometry of an IES profile: the measurements of how bright a
// real lamp is in each direction. The input is the text of the profile's file,
// and the result is a checked table of numbers.
//
// The problem. A scene may light a room with the lamps of a real catalog. Their
// makers measure each lamp, and publish the measurements as an IES profile, a
// text file in the format LM-63. src/render/frontend/delegate/ies_profile.h
// explains what a profile holds, how its two angles name a direction, and what
// its power is. The text cannot be used as it stands. The file may come from
// anyone and break the format, it counts its angles in one of several ways, and
// it may leave out what the lamp's symmetry repeats.
//
// The solution. ParseIesPhotometry turns the text into an IesPhotometry, which
// always has the same form:
//
// - The angles are those of LM-63's type C, in radians. They ascend.
// - The angles that a type C file leaves out by symmetry are filled in.
// - There is one brightness, in candelas, for each pair of angles.
//
// A text that cannot be brought into this form is refused, with the reason.
//
// An example. A file gives the vertical angles 0° and 90° and the one
// horizontal angle 0°, with 100 cd and 50 cd. One horizontal angle says that
// the lamp shines alike all around. So the table repeats the row at 360°:
//
//                      vertical angle
//                       0       π/2
//   horizontal   0     100 cd   50 cd        candelas: 100, 50, 100, 50
//   angle        2π    100 cd   50 cd
//
// What is left out. The profile may also say how the lamp dims or brightens as
// it is tilted. include/umbra/render/frontend/ies/ies_tilt.h parses that TILT
// data from the same text. The caller reads the file: this one opens none, and
// names no type of OpenUSD and no host copy.

#pragma once

#include <expected>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::ies {

// The photometry of an IES file (IESNA LM-63), checked: a table of how bright
// the lamp is, by direction. src/render/frontend/delegate/ies_profile.h
// explains the angles and the power.
//
// Every angle lies within its range, give or take 10⁻⁴ radians of rounding.
struct IesPhotometry {
  // The vertical angles, ascending, within 0 and π. The angle 0 is the
  // profile's nadir, straight down from the lamp, and π is straight up.
  std::vector<base::quantity::Radians<float>> vertical_angles;
  // The horizontal angles around the vertical, ascending, within 0 and 2π.
  // A type C profile's go up to the full turn. A type B profile's go up to π.
  std::vector<base::quantity::Radians<float>> horizontal_angles;
  // The luminous intensity, which is how bright the lamp is in one direction,
  // at each pair of angles. The values of the first horizontal angle come
  // first, one per vertical angle. Those of the second follow, and so on. So
  // with V vertical angles, the value at horizontal angle h and vertical angle
  // v is at position h · V + v. Each value is finite and not negative.
  std::vector<base::quantity::Candelas<float>> candelas;
  // The mean intensity over all directions, or over half of them when the
  // vertical angles cover only half. It is finite and above 0.
  base::quantity::Candelas<float> power{0.0F};
};

// Parses the photometry of `text`, the whole text of an IES file. Each candela
// is the file's number times the three factors that the file applies to all of
// them. It is not divided by the power. Fails with the reason when `text` is
// not a valid profile, or when its photometry is of type A. Throws nothing.
[[nodiscard]] std::expected<IesPhotometry, std::string> ParseIesPhotometry(
    const std::string& text);

}  // namespace umbra::render::frontend::ies

UMBRA_ASSUME_NONNULL_END
