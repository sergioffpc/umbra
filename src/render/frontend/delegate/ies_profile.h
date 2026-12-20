// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads an IES profile (IESNA LM-63) for a light. This file owns what a
// profile is. A light's profile shapes its emission by direction
// (shaping:ies:file). Ar reads the file, and OpenUSD's pxrIES parses its
// photometry. pxrIES keeps the candelas photometric, as UsdLux asks. pxrIES
// does not read the TILT data, so umbra parses that itself.
//
// What a profile is. An IES profile is the measured photometry of a real
// luminaire. It gives the luminous intensity I(θ, φ) in each direction
// around the luminaire, in candelas (lm/sr).
// include/umbra/render/frontend/delegate/light.h explains the photometric
// units. A goniophotometer samples I on a grid of angles.
//
// The file is text, in this order:
//
// 1. a version line;
// 2. keyword lines ([MANUFAC], [LUMCAT], ...);
// 3. the TILT line (see include/umbra/render/frontend/ies/ies_tilt.h);
// 4. the count of lamps, the lumens per lamp and a candela multiplier;
// 5. the counts of vertical and horizontal angles;
// 6. the photometric type, and the units and size of the luminous opening;
// 7. a ballast factor, a ballast-lamp photometric factor and the input
//    watts;
// 8. the vertical angles, then the horizontal angles;
// 9. the candelas, one row of vertical angles for each horizontal angle.
//
// An intensity is the candelas read times the candela multiplier and both
// ballast factors.
//
// Angles. The photometric type fixes what the angles mean. umbra holds type
// C, where the polar axis is the luminaire's vertical:
//
// - the vertical angle θ runs from 0 at the nadir to 180° at the zenith.
//   The nadir points straight down from the luminaire, along its light's
//   -Z axis.
// - the horizontal angle φ runs around that axis, from 0 to 360°.
//
// Type B turns the polar axis horizontal, for floodlights. pxrIES converts
// type B to type C by swapping the roles of the two angles. A light's
// rotation then puts the profile right. Type A, for automotive lamps, is
// refused.
//
// A symmetric luminaire's file may give only part of φ:
//
// - one angle, for a luminaire symmetric about its axis;
// - 0 to 90°, for one symmetric in each quadrant;
// - 0 to 180°, for one symmetric about a plane;
// - 90 to 270°.
//
// The read unfolds each into the full 0 to 360° by mirroring the rows.
//
// Power. pxrIES and umbra call the profile's mean intensity P its power, in
// candelas. P is the mean over the sphere, Ω = 4π sr:
//
//   P = (1 / Ω) ∫ I(θ, φ) dω,   dω = sin θ dθ dφ
//
// Ω is instead the hemisphere, 2π sr, when the vertical angles span no
// more than π/2 + 0.1 rad (about 95.7°). The profile's flux, in lumens, is P Ω.
// pxrIES integrates by the midpoint rule. Each cell of the grid adds
// Δφ Δθ sin(θ + Δθ / 2) times the mean of its four corners' candelas.
//
// A normalized profile (shaping:ies:normalize) scales a light's emission by
// I(θ, φ) / P rather than by I(θ, φ). It gives the light its shape but
// keeps its power. The profile holds the candelas as measured either way,
// with P alongside. A device takes only P from the profile, and no
// direction (include/umbra/render/backend/light/emitter.h).
//
// Sources:
// - Illuminating Engineering Society, "Approved Method: IES Standard File
//   Format for the Electronic Transfer of Photometric Data and Related
//   Information", ANSI/IES LM-63-19, 2019. It gives the file format and its
//   type C photometry.
// - pxrIES, from Cycles
//   (third_party/OpenUSD/pxr/imaging/plugin/hdEmbree/pxrIES/ies.cpp). It
//   gives the parse, the conversion to type C and the unfolding of
//   symmetries. The power is pxrIES's pxr_extra_process (pxrIES.cpp).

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
