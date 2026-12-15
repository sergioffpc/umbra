// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The TILT data of IES profiles (IESNA LM-63): how a lamp's output changes
// with the inclination at which its luminaire is mounted. A profile tells it
// on its TILT line: NONE when the output does not change, INCLUDE when the
// data follows that line, or the name of a file that holds it. The data is
// the lamp-to-luminaire geometry (1, 2 or 3), the count of tilt angles, the
// angles, in degrees in the file, ascending within 0 and 180, and as many
// multiplying factors. Each instance of a light scales its emission by the
// tilt factor at its own inclination. It holds no OpenUSD type. This file
// owns TILT data and the tilt factor.
//
// A profile's candelas (see src/delegate/ies_profile.h) are measured with the
// luminaire aimed straight down. Some lamps, metal halide ones among them, emit
// a flux that depends on the position they burn in; the TILT data gives, for
// such a lamp, the factor F(α) (dimensionless, 1 for no change) by which the
// luminaire's whole distribution scales when it is mounted at the inclination
// α: the angle between its nadir and the direction of gravity, 0 when it
// hangs aimed down, 90° when it aims level, 180° when it aims up. The
// intensity of an instance mounted at α is I(θ, φ) · F(α), at every angle
// (θ, φ) of the profile alike: F changes the luminaire's output, not its shape.
// The geometry says how the lamp sits in the luminaire (1 for a lamp vertical
// when the luminaire aims down, 2 and 3 for horizontal lamps that tilt in
// different planes with it); F is already measured for it, so the tilt factor
// does not depend on it.
//
// umbra takes the light's nadir as its -Z axis, and gravity as the
// opposite of the stage's up axis. Between two tilt angles F is linear in
// α; before the first or beyond the last, it holds that angle's factor.
// Each instance's α is taken at the frame (Glossary: tilt factor), and F
// applies whether or not the profile is normalized: normalizing keeps a
// profile's power as measured, and F is how that power changes with the
// mounting.
//
// Sources:
// - Illuminating Engineering Society, "Approved Method: IES Standard File
//   Format for the Electronic Transfer of Photometric Data and Related
//   Information", ANSI/IES LM-63-19, 2019; the TILT line and its data.

#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The TILT data of a profile, checked.
struct IesTilt {
  // The lamp-to-luminaire geometry: 1, 2 or 3. The tilt factor does not
  // depend on it.
  std::uint8_t geometry = 1;
  // The tilt angles, strictly ascending within 0 and π: the file's degrees,
  // converted as it is parsed.
  std::vector<core::Radians<double>> angles;
  // The multiplying factor at each angle, finite and not negative.
  std::vector<float> factors;

  friend bool operator==(const IesTilt&, const IesTilt&) = default;
};

// A profile whose lamp's output does not change with its inclination
// (TILT=NONE).
struct IesTiltNone {
  friend bool operator==(const IesTiltNone&, const IesTiltNone&) = default;
};

// A profile whose TILT data is in another file, by the name the profile
// gives it (TILT=<file>).
struct IesTiltFile {
  // The file's name as the line gives it, white space around it trimmed,
  // relative to the profile's own location.
  std::string name;

  friend bool operator==(const IesTiltFile&, const IesTiltFile&) = default;
};

// What a profile's TILT line says.
using IesTiltLine = std::variant<IesTiltNone, IesTilt, IesTiltFile>;

// What the TILT line of the profile `text` says, with its data when it
// includes it: TILT=INCLUDE, with nothing between the equals sign and
// INCLUDE. Values are separated by white space or commas, and the count is
// an integer. Fails with why when the profile has no TILT line or its
// included data is not valid.
[[nodiscard]] std::expected<IesTiltLine, std::string> ParseIesTiltLine(
    std::string_view text);

// The TILT data of the TILT file `text`, which holds that data alone.
// Fails with why when it is not valid.
[[nodiscard]] std::expected<IesTilt, std::string> ParseIesTiltFile(
    std::string_view text);

// The stage's up axis, the opposite of the direction of gravity: +Y or +Z
// in world space, as UsdGeom's upAxis gives it.
enum class UpAxis : std::uint8_t { kY, kZ };

// The inclination, within 0 and π, of a light placed by
// `light_to_world`: the angle between the nadir of its profile, its -Z axis,
// carried into the world, and the stage's down direction, the opposite of
// `up_axis`. 0 when its -Z axis has no length.
[[nodiscard]] core::Radians<double> IesInclination(
    const math::Transformd<math::Light, math::World>& light_to_world,
    UpAxis up_axis);

// The factor that `tilt` gives at `inclination`: linear between the two tilt
// angles around it, and the factor of the first or the last angle before or
// beyond them. `tilt` holds one angle or more, and as many factors, as the
// parsers give it.
[[nodiscard]] float IesTiltFactor(const IesTilt& tilt,
                                  core::Radians<double> inclination);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
