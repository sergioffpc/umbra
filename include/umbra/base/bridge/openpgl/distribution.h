// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Open PGL's own reading of a trained guiding field, by its CPU code: the
// density of a direction at a point, and a direction drawn there. A render
// reads a field with umbra's own code, which CPU and GPU devices share
// (include/umbra/render/backend/guiding/guiding_field.h). This file gives the
// answers that code is checked against, and timed against.
//
// Open PGL reads a field in two steps, as umbra's reader does. First it
// chooses, at the point, the region whose lobes answer, with a random number.
// Then it evaluates those lobes, for a density or for a drawn direction. Both
// answers here come from the one region that the first step chose.

#pragma once

#include <expected>
#include <optional>

#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::openpgl {

// What Open PGL answers at one point, from the region it chose there.
struct Answer {
  // The density per steradian of the direction asked about.
  float density = 0;
  // The direction drawn.
  math::Directionf<math::World> drawn;
  // The density per steradian of `drawn`.
  float drawn_density = 0;
};

// Open PGL's sampling distribution of a field: what it reads the field with.
// One thread uses it at a time, since each answer rewrites it.
class UMBRA_OWNER Distribution {
 public:
  // The distribution of `field`, which outlives it and does not train while
  // it is read. Fails with kFailedPrecondition when the field has learned
  // nothing, or when its training failed, and with kResourceExhausted when
  // Open PGL cannot make the distribution.
  [[nodiscard]] static std::expected<Distribution, core::Error> Of(
      const Field& field);

  // Open PGL's answer at `position`, with `choice` choosing the region, as
  // GuidingField::Choose does: the density toward `toward`, and a direction
  // drawn with `uniform`, as ChosenRegion::Sample draws it. `choice` and
  // `uniform` lie in [0, 1). With `normal`, the region's density is first
  // multiplied by the cosine with `normal`, as ChosenRegion::TimesCosine
  // does. None when the field has no answer at `position`: outside its box,
  // or where the region chosen has no lobes.
  [[nodiscard]] std::optional<Answer>
  At(const math::Pointf<math::World>& position, float choice,
     const math::Directionf<math::World>& toward,
     const math::Point2f<math::UnitSquare>& uniform,
     const std::optional<math::Directionf<math::World>>& normal = std::nullopt);

 private:
  // Releases `distribution`, Open PGL's.
  static void Release(void* distribution);

  // Owns `distribution`, made for `field`.
  Distribution(void* field, void* distribution)
      : field_(field), handle_(distribution) {}

  // Open PGL's field, which the Field that made this distribution owns.
  void* field_;
  // Open PGL's distribution, whose type only the bridge's sources see.
  core::HandleOwner<void * UMBRA_NULLABLE, &Distribution::Release> handle_;
};

}  // namespace umbra::base::bridge::openpgl

UMBRA_ASSUME_NONNULL_END
