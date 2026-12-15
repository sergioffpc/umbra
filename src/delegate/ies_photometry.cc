// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The parse of an IES profile's photometry, through pxrIES, checked into the
// candela table a light holds. What a profile is, its type C angles and its
// power are explained in src/delegate/ies_profile.h.
//
// How the photometry is parsed:
//   1. Parse the text with pxrIES, refuse type A photometry, convert type B
//      to type C and unfold the symmetries into the full 0 to 360°, angles in
//      radians (PxrIESFile's process), then integrate its power
//      (pxr_extra_process).
//   2. Check the table: angles finite and ascending within their ranges,
//      one candela per pair of angles, each finite and not negative, and a
//      power above 0.
//   3. Flatten pxrIES's rows, one per horizontal angle, into one array.
// Every exception pxrIES throws is caught and becomes the reason the profile
// is not read.

#include "ies_photometry.h"

#include <pxr/imaging/plugin/hdEmbree/pxrIES/ies.h>
#include <pxr/imaging/plugin/hdEmbree/pxrIES/pxrIES.h>
#include <pxr/pxr.h>

#include <algorithm>
#include <cmath>
#include <exception>
#include <expected>
#include <format>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "host_copy.h"
#include "umbra/core/quantity.h"

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

namespace {

// Why a profile is not read.
using Failure = std::unexpected<std::string>;

// How far outside its range an angle may be: pxrIES's tolerance.
constexpr core::Radians<float> kAngleTolerance(1e-4F);

// The angles of `values`, in radians as pxrIES gives them.
host::HostBuffer<core::Radians<float>> AnglesOfRadians(
    std::span<const float> values) {
  host::HostBuffer<core::Radians<float>> angles;
  angles.reserve(values.size());
  for (const float value : values) {
    angles.emplace_back(value);
  }
  return angles;
}

// Whether `angles` are finite, do not descend, and are within
// 0 and `limit`, give or take kAngleTolerance: what a lookup by angle into
// the table needs.
bool IsAscendingWithin(std::span<const core::Radians<float>> angles,
                       core::Radians<float> limit) {
  // A NaN is within nothing.
  return !angles.empty() &&
         std::ranges::all_of(angles,
                             [&](core::Radians<float> angle) {
                               return angle >= -kAngleTolerance &&
                                      angle <= limit + kAngleTolerance;
                             }) &&
         std::ranges::is_sorted(angles);
}

// Whether every one of `candelas` is finite and not negative: an
// intensity, in candelas, can be neither.
bool IsIntensityTable(std::span<const float> candelas) {
  return std::ranges::all_of(candelas, [](float candela) {
    return std::isfinite(candela) && candela >= 0.0F;
  });
}

// A profile as pxrIES reads it. It loads as PxrIESFile::load does, except
// for type A photometry, which pxrIES's conversion (process_type_a) reads
// past the end of its angles for.
class Profile final : public pxr::PxrIESFile {
 public:
  // Parses `text` and converts it to type C, its symmetries unfolded, with
  // its power. pxrIES's parse returns false on a malformed file, and its
  // process on a table without angles.
  std::expected<void, std::string> Load(const std::string& text) {
    clear();
    if (!parse(text)) {
      return Failure("it is not an IES (LM-63) profile");
    }
    if (type == TYPE_A) {
      return Failure("its photometry is of type A, which umbra does not read");
    }
    if (!process()) {
      return Failure("it has no angles");
    }
    pxr_extra_process();
    return {};
  }

  // Its table, once loaded, checked: what pxrIES does not check (it
  // forgives files outside the standard) and the devices rely on.
  [[nodiscard]] std::expected<host::IesProfile, std::string> Table() const {
    constexpr core::Radians<float> kHalfTurn(std::numbers::pi_v<float>);
    host::HostBuffer<core::Radians<float>> vertical = AnglesOfRadians(v_angles);
    if (!IsAscendingWithin(vertical, kHalfTurn)) {
      return Failure("its vertical angles do not ascend within 0 and 180");
    }
    host::HostBuffer<core::Radians<float>> horizontal =
        AnglesOfRadians(h_angles);
    if (!IsAscendingWithin(horizontal, 2.0F * kHalfTurn)) {
      return Failure("its horizontal angles do not ascend within 0 and 360");
    }
    host::IesProfile profile{
        .vertical_angles = std::move(vertical),
        .horizontal_angles = std::move(horizontal),
        .candelas = {},
        .power = power(),
        .normalization = host::Normalization::kUnnormalized,
        .tilt = std::nullopt,
    };
    // pxrIES holds one row of vertical angles per horizontal angle; the
    // table keeps that order, flattened.
    profile.candelas.reserve(v_angles.size() * h_angles.size());
    for (const std::vector<float>& row : intensity) {
      profile.candelas.insert(profile.candelas.end(), row.begin(), row.end());
    }
    if (profile.candelas.size() != v_angles.size() * h_angles.size() ||
        !IsIntensityTable(profile.candelas)) {
      return Failure("its intensities are missing, negative or not finite");
    }
    if (!std::isfinite(profile.power) || profile.power <= 0.0F) {
      return Failure("it emits nothing");
    }
    return profile;
  }
};

}  // namespace

std::expected<host::IesProfile, std::string> ParseIesPhotometry(
    const std::string& text) {
  try {
    Profile profile;
    if (auto loaded = profile.Load(text); !loaded.has_value()) {
      return Failure(std::move(loaded.error()));
    }
    return profile.Table();
  } catch (const std::exception& error) {
    // Such as memory that runs out.
    return Failure(std::format("pxrIES cannot read it ({})", error.what()));
  }
}

}  // namespace umbra::delegate::internal
