// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Lengths in the stage's units, as Hydra gives them, in meters, as the host
// copies hold them.

#ifndef UMBRA_DELEGATE_METERS_H_
#define UMBRA_DELEGATE_METERS_H_

#include <Imath/ImathMatrix.h>

#include <span>

#include "host_copy.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The motion samples of a transform in scene units, each in meters: its
// translation, the first three numbers of its last row, is a length, scaled
// by `meters_per_unit`; the rest is not.
[[nodiscard]] inline host::HostBuffer<Imath::M44d> TransformsInMeters(
    std::span<const Imath::M44d> transforms, double meters_per_unit) {
  host::HostBuffer<Imath::M44d> converted(transforms.begin(), transforms.end());
  for (Imath::M44d& transform : converted) {
    for (double& component :
         std::span(std::span(transform.x).back()).first<3>()) {
      component *= meters_per_unit;
    }
  }
  return converted;
}

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_METERS_H_
