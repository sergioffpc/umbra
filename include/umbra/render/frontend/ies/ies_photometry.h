// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Parses an IES profile's photometry from the text of its file. The result
// is the candela table the file gives, and its power. The TILT data is left
// out: include/umbra/render/frontend/ies/ies_tilt.h parses it from the same
// text. This file opens no file, and names no OpenUSD type and no host copy.
// src/render/frontend/delegate/ies_profile.h reads the file, fills a light's
// host copy and explains what a profile is.

#pragma once

#include <expected>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::ies {

// The photometry an IES file (IESNA LM-63) gives, checked. It is in type C,
// with its symmetries unfolded. src/render/frontend/delegate/ies_profile.h
// explains the angles and the power.
struct IesPhotometry {
  // The vertical angles, ascending, within 0 and π. The angle 0 is the
  // profile's nadir.
  std::vector<base::quantity::Radians<float>> vertical_angles;
  // The horizontal angles, ascending, within 0 and 2π.
  std::vector<base::quantity::Radians<float>> horizontal_angles;
  // The luminous intensity at each pair of angles. For each horizontal
  // angle, it holds one value per vertical angle. The horizontal angles
  // follow one after another. Each value is finite and not negative.
  std::vector<base::quantity::Candelas<float>> candelas;
  // Its mean intensity over the sphere or the hemisphere. It is finite and
  // above 0.
  base::quantity::Candelas<float> power{0.0F};
};

// Parses the photometry of `text`, the whole text of an IES file. The
// candelas are as the file measures them, not divided by the power. Fails
// with the reason when `text` is not a valid profile. Throws nothing.
[[nodiscard]] std::expected<IesPhotometry, std::string> ParseIesPhotometry(
    const std::string& text);

}  // namespace umbra::render::frontend::ies

UMBRA_ASSUME_NONNULL_END
