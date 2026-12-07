// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// IES profiles (IESNA LM-63), read through Ar and parsed by OpenUSD's
// pxrIES, which keeps their candelas photometric, as UsdLux asks, and their
// TILT data, which pxrIES does not read, parsed by umbra. A light's profile
// shapes its emission by direction (shaping:ies:file); this file owns what
// a profile is.
//
// An IES profile is the measured photometry of a real luminaire: its
// luminous intensity I(θ, φ), in candelas (lm/sr; see src/delegate/light.h
// for the photometric units), in each direction around it, sampled on a
// grid of angles by a goniophotometer. The file is text: a version line,
// keyword lines ([MANUFAC], [LUMCAT], ...), the TILT line (see
// src/delegate/ies_tilt.h), then numbers: the count of lamps, the lumens
// per lamp, a candela multiplier, the counts of vertical and horizontal
// angles, the photometric type, the units and size of the luminous
// opening, a ballast factor, a ballast-lamp photometric factor, the input
// watts, the vertical angles, the horizontal angles, and the candelas, one
// row of vertical angles for each horizontal angle. The intensities read
// are the candelas times the candela multiplier and both ballast factors.
//
// The photometric type fixes what the angles mean. In type C, the one
// umbra holds, the polar axis is the luminaire's vertical: the vertical
// angle θ runs from 0 at the nadir (straight down from the luminaire, its
// light's -Z axis) to 180° at the zenith, and the horizontal angle φ runs
// around that axis from 0 to 360°. Type B turns the polar axis horizontal
// (floodlights); pxrIES converts it to type C by swapping the roles of the
// two angles, which a light's rotation makes right. Type A (automotive
// lamps) is refused. A file may give only part of φ, when the luminaire is
// symmetric: one angle (symmetric about its axis), 0 to 90° (in each
// quadrant), 0 to 180° (about a plane), or 90 to 270°; the read unfolds
// each into the full 0 to 360°, mirroring the rows.
//
// The profile's power is its mean intensity, in candelas,
//   P = (1 / Ω) ∫ I(θ, φ) dω, with dω = sin θ dθ dφ,
// over the sphere (Ω = 4π sr), or over the hemisphere (Ω = 2π sr) when the
// vertical angles span no more than π/2 + 0.1 rad (about 95.7°); its flux
// in lumens is P Ω. pxrIES computes it by the midpoint rule: each cell
// of the grid contributes Δφ Δθ sin(θ + Δθ / 2) times the mean of its four
// corners' candelas. A profile that is normalized (shaping:ies:normalize)
// scales a light's emission by I(θ, φ) / P instead of I(θ, φ): it gives the
// light its shape but keeps its power. The candelas are held as measured
// either way, with the power alongside. No device evaluates the profile:
// the integrator is a placeholder.
//
// Sources:
// - Illuminating Engineering Society, "Approved Method: IES Standard File
//   Format for the Electronic Transfer of Photometric Data and Related
//   Information", ANSI/IES LM-63-19, 2019; the file format and its type C
//   photometry. The parse, the conversion to type C and the unfolding of
//   symmetries are pxrIES's, from Cycles
//   (third_party/OpenUSD/pxr/imaging/plugin/hdEmbree/pxrIES/ies.cpp); the
//   power is pxrIES's pxr_extra_process (pxrIES.cpp).

#ifndef UMBRA_DELEGATE_IES_PROFILE_H_
#define UMBRA_DELEGATE_IES_PROFILE_H_

#include <expected>
#include <string>

#include "host_copy.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// A profile read, with its TILT data or why it is not read.
struct ReadProfile {
  // The profile, angles in radians, its normalization left kUnnormalized
  // for the light to set.
  host::IesProfile profile;
  // Why its TILT data is not read: its TILT file does not resolve, cannot
  // be opened, or does not hold valid data, or its included data is not
  // valid. The profile is read without it. Empty when it is read.
  std::string tilt_not_read;
};

// The profile of the file that Ar resolved to `resolved`, in type C, its
// symmetries unfolded, unnormalized, with its TILT data: included, or in
// the file its TILT line names, which Ar resolves next to it. Fails with
// why when the file cannot be opened or is not a valid profile.
[[nodiscard]] std::expected<ReadProfile, std::string> ReadIesProfile(
    const std::string& resolved);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_IES_PROFILE_H_
