// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Parses the TILT data of an IES profile, and computes from it how much a lamp
// dims or brightens by the way it is mounted. This file owns TILT data, the
// inclination and the tilt factor.
//
// The problem. An IES profile is a measured table of how bright a lamp is in
// each direction (src/render/frontend/delegate/ies_profile.h). The lamp is
// measured inside its luminaire, the housing that holds and aims it, while the
// luminaire aims straight down. Some lamps, such as metal halide lamps, send
// out more light or less by the position they burn in. Mount the same luminaire
// to light a wall, and the measured table is too bright or too dark.
//
// The solution. For such a lamp, the profile also holds TILT data: a second,
// short table. Each line of it is a tilt angle, which says how far the
// luminaire is turned from aiming down, and a factor, which says how much of
// the measured light is left there. umbra finds the angle that each lamp of the
// scene is mounted at, reads the factor off the table, and multiplies the
// lamp's light by it. That number is the tilt factor. A tilt factor of 0.6
// leaves 60% of the light. A tilt factor of 1 changes nothing.
//
// The inclination. The profile calls the direction that the luminaire aims at
// its nadir. The inclination α is the angle between the nadir, as the lamp is
// mounted, and straight down:
//
//     ━━━┳━━━               ┃
//        │                  ┃                  ▲
//        │                  ┣─────▶ nadir      │ nadir
//        ▼ nadir            ┃                  │
//                           ┃               ━━━┻━━━
//      α = 0°            α = 90°            α = 180°
//    aims down          aims level          aims up
//
// In umbra, a light aims along its −Z axis, so that axis is the nadir. Down is
// the opposite of the stage's up axis: a USD scene says which of its axes
// points up, Y or Z.
//
// The factor between two angles. The table gives the factor F at a few angles
// only. Between two of them, F changes in a straight line. Before the first
// angle and beyond the last, F stays as it is at that angle. Here the table
// holds two angles, 30° with 0.5 and 60° with 0.7:
//
//      F
//      ▲
//   0.7│                    ●━━━━━━━━━━━━━━━━━━━━━━━━
//      │                ·
//   0.6│            ·
//      │        ·
//   0.5│━━━━●
//      └────┬───────┬───────┬───────────────────────┬─▶ α
//          30°     45°     60°                    180°
//
// A lamp at 45° is halfway between the two, so its tilt factor is 0.6. One at
// 10° has 0.5, and one at 180° has 0.7.
//
// What the factor changes. It multiplies the brightness in every direction
// alike. The lamp gives more light or less, and spreads it as before. A scene
// may place one light many times. Each placement is an instance, with an
// inclination and a tilt factor of its own. The inclination is taken once per
// frame (see tilt factor in GLOSSARY.md). The factor also applies to a
// normalized profile, one that shapes the light and leaves its total to the
// scene. Normalizing divides by the light as it was measured, and the factor
// says how that light changes with the mounting.
//
// The TILT line. A line of the profile starts with "TILT=", and says where the
// TILT data is:
//
// - TILT=NONE: there is none, and the output does not change;
// - TILT=INCLUDE: the data follows the line;
// - TILT= and the name of a file: that file holds the data, and nothing else.
//
// The data holds numbers, in this order. An example stands on the right:
//
//   1. the lamp-to-luminaire geometry      1
//   2. the count of tilt angles            3
//   3. the tilt angles, in degrees         0    90   180
//   4. a factor for each angle             1.0  0.6  0.2
//
// The tilt angles ascend within 0 and 180. The geometry is 1, 2 or 3, and says
// how the lamp sits inside the luminaire (see LampGeometry). The factors are
// already measured with the lamp in that place, so umbra reads the geometry,
// and the tilt factor does not depend on it.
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
  // The lamp stands upright when the luminaire aims down.
  kVertical = 1,
  // The lamp lies level when the luminaire aims down, along the axis that the
  // luminaire tilts about. So it stays level as the luminaire tilts.
  kHorizontalAlongAxis = 2,
  // The lamp lies level when the luminaire aims down, across the axis that the
  // luminaire tilts about. So it tilts with the luminaire, toward standing on
  // one end.
  kHorizontalAcrossAxis = 3,
};

// The TILT data of a profile, checked: a table of one or more tilt angles,
// with a factor for each.
struct IesTilt {
  // The lamp-to-luminaire geometry. The tilt factor does not depend on it.
  LampGeometry geometry = LampGeometry::kVertical;
  // The tilt angles, strictly ascending within 0 and π. The parse converts
  // them from the file's degrees.
  std::vector<base::quantity::Radians<double>> angles;
  // The factor at each angle, in the order of the angles and as many. It is
  // finite and not negative, and has no unit.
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

// Parses the TILT line of the profile `text`, with the data that the line
// includes. The line includes data only as TILT=INCLUDE, with nothing between
// the equals sign and INCLUDE. White space or commas separate the values, and
// the count is an integer. Fails with the reason when the profile has no TILT
// line, when the line is empty after the equals sign, or when its included data
// is not valid.
[[nodiscard]] std::expected<IesTiltLine, std::string> ParseIesTiltLine(
    std::string_view text);

// Parses the TILT file `text`, which holds TILT data alone. Fails with the
// reason when the data is not valid.
[[nodiscard]] std::expected<IesTilt, std::string> ParseIesTiltFile(
    std::string_view text);

// The stage's up axis, the direction opposite to gravity. It is +Y or +Z in
// world space, the coordinate space of the whole scene
// (include/umbra/base/math/spaces.h). A USD stage gives it as its upAxis.
enum class UpAxis : std::uint8_t { kY, kZ };

// Returns the inclination, within 0 and π, of a light that `light_to_world`
// places in the scene. The inclination is the angle between two directions:
//
// - the nadir of the light's profile, its −Z axis, carried into world space;
// - the stage's down direction, opposite to `up_axis`.
//
// Only how the light is turned counts, not where it is or how large. A
// transform may flatten the light, so that its −Z axis has no length in world
// space and aims nowhere. The inclination is then 0.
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
