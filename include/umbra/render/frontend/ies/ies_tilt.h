// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Parses the TILT data of IES profiles (IESNA LM-63), and computes each
// instance's tilt factor from it. This file owns TILT data and the tilt
// factor. It holds no OpenUSD type.
//
// What TILT data is. TILT data says how a lamp's output changes with the
// inclination at which its luminaire is mounted. A profile's candelas (see
// src/render/frontend/delegate/ies_profile.h) are measured with the luminaire
// aimed straight down. Some lamps, such as metal halide lamps, emit a flux that
// depends on the position they burn in. For such a lamp, the TILT data gives
// the factor F(α), dimensionless and 1 for no change.
//
// F(α) scales the luminaire's whole distribution when it is mounted at the
// inclination α. α is the angle between the luminaire's nadir and the
// direction of gravity:
//
// - 0 when the luminaire hangs aimed down;
// - 90° when it aims level;
// - 180° when it aims up.
//
// An instance mounted at α has the intensity I(θ, φ) · F(α), at every angle
// (θ, φ) of the profile alike. F changes the luminaire's output, not its
// shape.
//
// The TILT line. A profile's TILT line says one of three things:
//
// - NONE: the output does not change;
// - INCLUDE: the data follows the line;
// - the name of a file that holds the data.
//
// The data holds, in order:
//
// 1. the lamp-to-luminaire geometry, 1, 2 or 3;
// 2. the count of tilt angles;
// 3. the tilt angles, in degrees, ascending within 0 and 180;
// 4. as many multiplying factors.
//
// The geometry says how the lamp sits in the luminaire. 1 is a lamp that is
// vertical when the luminaire aims down. 2 and 3 are horizontal lamps that
// tilt with the luminaire in different planes. F is already measured for
// the geometry, so the tilt factor does not depend on it.
//
// The tilt factor. umbra takes the light's -Z axis as the nadir, and the
// opposite of the stage's up axis as the direction of gravity. Between two
// tilt angles, F is linear in α. Before the first angle or beyond the last,
// F holds that angle's factor. Each instance's α is taken at the frame (see
// tilt factor in GLOSSARY.md).
//
// F applies whether or not the profile is normalized. Normalizing keeps a
// profile's power as measured, and F says how that power changes with the
// mounting.
//
// Sources:
// - Illuminating Engineering Society, "Approved Method: IES Standard File
//   Format for the Electronic Transfer of Photometric Data and Related
//   Information", ANSI/IES LM-63-19, 2019. It gives the TILT line and its
//   data.

#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::ies {

// How the lamp sits in the luminaire: LM-63's lamp-to-luminaire geometry.
// Each enumerator holds the number the file writes for it.
enum class LampGeometry : std::uint8_t {
  // A lamp that is vertical when the luminaire aims down.
  kVertical = 1,
  // A horizontal lamp, whose tilt angles lie in the plane of its axis.
  kHorizontalAlongAxis = 2,
  // A horizontal lamp, whose tilt angles lie across its axis.
  kHorizontalAcrossAxis = 3,
};

// The TILT data of a profile, checked.
struct IesTilt {
  // The lamp-to-luminaire geometry. The tilt factor does not depend on it.
  LampGeometry geometry = LampGeometry::kVertical;
  // The tilt angles, strictly ascending within 0 and π. The parse converts
  // them from the file's degrees.
  std::vector<base::quantity::Radians<double>> angles;
  // The multiplying factor at each angle, finite and not negative.
  std::vector<float> factors;

  friend bool operator==(const IesTilt&, const IesTilt&) = default;
};

// A profile whose lamp's output does not change with its inclination
// (TILT=NONE).
struct IesTiltNone {
  friend bool operator==(const IesTiltNone&, const IesTiltNone&) = default;
};

// A profile whose TILT data is in another file (TILT=<file>).
struct IesTiltFile {
  // The file's name as the line gives it, with the white space around it
  // trimmed. The name is relative to the profile's own location.
  std::string name;

  friend bool operator==(const IesTiltFile&, const IesTiltFile&) = default;
};

// What a profile's TILT line says.
using IesTiltLine = std::variant<IesTiltNone, IesTilt, IesTiltFile>;

// Parses the TILT line of the profile `text`, with the data the line
// includes. The line includes data only as TILT=INCLUDE, with nothing
// between the equals sign and INCLUDE. White space or commas separate the
// values, and the count is an integer. Fails with the reason when the
// profile has no TILT line or its included data is not valid.
[[nodiscard]] std::expected<IesTiltLine, std::string> ParseIesTiltLine(
    std::string_view text);

// Parses the TILT file `text`, which holds TILT data alone. Fails with the
// reason when the data is not valid.
[[nodiscard]] std::expected<IesTilt, std::string> ParseIesTiltFile(
    std::string_view text);

// The stage's up axis, opposite to the direction of gravity. It is +Y or +Z
// in world space, as UsdGeom's upAxis gives it.
enum class UpAxis : std::uint8_t { kY, kZ };

// Returns the inclination, within 0 and π, of a light placed by
// `light_to_world`. The inclination is the angle between two directions:
//
// - the nadir of the light's profile, its -Z axis, carried into world
//   space;
// - the stage's down direction, opposite to `up_axis`.
//
// Returns 0 when the -Z axis has no length in world space.
[[nodiscard]] base::quantity::Radians<double> IesInclination(
    const base::math::Transformd<base::math::Light, base::math::World>&
        light_to_world,
    UpAxis up_axis);

// Returns the factor that `tilt` gives at `inclination`. It is linear
// between the two tilt angles around `inclination`. Before the first angle
// or beyond the last, it is that angle's factor. `tilt` holds one angle or
// more, and as many factors, as the parsers give it.
[[nodiscard]] float IesTiltFactor(const IesTilt& tilt,
                                  base::quantity::Radians<double> inclination);

}  // namespace umbra::render::frontend::ies

UMBRA_ASSUME_NONNULL_END
