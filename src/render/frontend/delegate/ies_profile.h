// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads an IES profile for a light. This file owns what a profile is.
//
// The problem. A real lamp does not shine evenly. A street lamp throws its
// light along the street, and little of it upward. Its reflector and its glass
// decide that, and to follow every ray through them would be slow. The maker of
// the lamp has already measured the result.
//
// What a profile is. An IES profile is that measurement: a table of the lamp's
// intensity in each direction, in candelas
// (include/umbra/render/frontend/delegate/light.h). The Illuminating
// Engineering Society defines its file format, LM-63. The instrument that
// measures it, a goniophotometer, moves around the lamp and takes readings on a
// grid of angles.
//
// The angles. A direction from the lamp is given by two. The profile here is of
// type C, where both count around the vertical line through the lamp:
//
//             θ = 180°, the zenith
//                  │
//                  │
//                  ●──────── θ = 90°
//                 ╱│
//               ╱  │         θ: from straight down
//             ╱  θ │         φ: around the vertical line
//                  ▼
//             θ = 0°, the nadir
//
// - θ, the vertical angle, is 0 straight down and 180° straight up. Straight
//   down is the −Z axis of the light that has the profile.
// - φ, the horizontal angle, goes around that line, from 0 to 360°.
//
// There are two other types. Type B, for floodlights, has its line lying level.
// pxrIES, the parser from OpenUSD, turns it into the form above by swapping the
// two angles. The rotation of the light then has to put it right. Type A, for
// the lamps of cars, is refused.
//
// Symmetry. Many lamps shine alike on several sides, and the file then gives
// only a part of φ. pxrIES fills in the rest of a type C profile, to the full 0
// to 360°:
//
// - one angle: the lamp is the same all around, and that row is used for every
//   φ;
// - 0 to 90°: the four quarters are alike, so the row at 100° is that at 80°,
//   and so on;
// - 0 to 180°: the two halves mirror each other;
// - 90 to 270°: this is one half too. pxrIES first subtracts 90° from each
//   angle, and then mirrors the half as above.
//
// A type B profile fills only 0 to 180° in each of the two angles. Where the
// file gives 0 to 90°, pxrIES mirrors it to −90 to 90° first, and then adds
// 90°.
//
// Power. The power P of a profile is its mean intensity over all directions, in
// candelas. A lamp of 100 cd in every direction has P = 100. A light may ask
// for a normalized profile (shaping:ies:normalize). Its emission is then scaled
// by I / P instead of by the intensity I. So it has the shape of the measured
// lamp, and sends as much light as without the profile.
//
// The mean is a sum over the cells of the grid. Each cell adds the mean of its
// four corners, times its solid angle, the share of all directions that it
// covers (include/umbra/render/backend/density/density.h):
//
//   P = (1 / Ω) · Σ I_cell · sin(θ_center) · Δθ · Δφ
//
// The sine is there because the cells near the two poles are narrow. Ω is all
// the directions together, 4π for the full sphere. When the vertical angles
// span no more than about 95.7° (π/2 + 0.1 rad), the lamp shines to one side
// only, and Ω is the half sphere, 2π. P times Ω is the flux of the lamp, in
// lumens.
//
// The host copy holds the intensities as measured, with P beside them. A device
// takes only P from the profile, and no direction
// (include/umbra/render/backend/light/emitter.h).
//
// The file. It is text, in this order:
//
// 1. a version line;
// 2. keyword lines ([MANUFAC], [LUMCAT], ...);
// 3. the TILT line, for lamps whose light depends on how they are mounted
//    (include/umbra/render/frontend/ies/ies_tilt.h);
// 4. the count of lamps, the lumens per lamp and a candela multiplier;
// 5. the counts of vertical and horizontal angles;
// 6. the photometric type, and the units and size of the luminous opening;
// 7. a ballast factor, a ballast-lamp photometric factor and the input watts;
// 8. the vertical angles, then the horizontal angles;
// 9. the candelas, one row of vertical angles for each horizontal angle.
//
// An intensity is the number in the row, times the candela multiplier and both
// ballast factors. pxrIES reads all but the TILT data, which umbra parses
// itself.
//
// Sources:
// - Illuminating Engineering Society, "Approved Method: IES Standard File
//   Format for the Electronic Transfer of Photometric Data and Related
//   Information", ANSI/IES LM-63-19, 2019; the file format and its type C
//   photometry.
// - pxrIES, from Cycles
//   (third_party/OpenUSD/pxr/imaging/plugin/hdEmbree/pxrIES/ies.cpp); the
//   parse, the conversion of type B and the unfolding of symmetries. The power
//   is pxr_extra_process, in pxrIES.cpp.

#pragma once

#include <expected>
#include <string>

#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

// A profile as read, with its TILT data or the reason the TILT data is not
// read.
struct ReadProfile {
  // The profile. Its normalization stays kUnnormalized, for the light to
  // set.
  scene::IesProfile profile;
  // Why the TILT data is not read, or empty when it is. The TILT file may
  // not resolve, not open, or not hold valid data. Included data may not be
  // valid. The profile is read without the TILT data.
  std::string tilt_not_read;
};

// Reads the profile of the file that Ar resolved to `resolved`. The profile
// is in type C, its symmetries unfolded, and unnormalized. Its TILT data is
// included in the file, or in a TILT file that Ar resolves next to it.
// Fails with the reason when the file does not open or is not a valid
// profile.
[[nodiscard]] std::expected<ReadProfile, std::string> ReadIesProfile(
    const std::string& resolved);

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
