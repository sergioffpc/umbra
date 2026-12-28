// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a distribution calls Open PGL's C API to read a trained field.
//
// 1. Of makes Open PGL's surface sampling distribution of the field, once.
// 2. At fills it at a point: Open PGL finds the point's region, chooses the
//    region that answers with the random number it is given, and turns its
//    lobes toward the point. Then it gives the density of one direction, and
//    draws another.
//
// Open PGL checks nothing that At hands it which could make it print: a point
// outside the field's box is no error, only a point without an answer.

#include "umbra/base/bridge/openpgl/distribution.h"

#include <openpgl/common.h>
#include <openpgl/data.h>  // IWYU pragma: keep, for PGLString and PGLZeroValueSampleData, which field.h needs first.
#include <openpgl/field.h>
#include <openpgl/surfacesamplingdistribution.h>

#include <expected>
#include <optional>

#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/core/error.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"

namespace umbra::base::bridge::openpgl {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

void Distribution::Release(void* distribution) {
  pglReleaseSurfaceSamplingDistribution(
      static_cast<PGLSurfaceSamplingDistribution>(distribution));
}

std::expected<Distribution, Error> Distribution::Of(const Field& field) {
  if (field.state_ != Field::State::kTrained) {
    return std::unexpected(
        Error(ErrorCode::kFailedPrecondition,
              "Open PGL: cannot read a field that has learned nothing"));
  }
  auto* const pgl_field = static_cast<PGLField>(field.handle_.get());
  auto* const distribution = pglFieldNewSurfaceSamplingDistribution(pgl_field);
  if (distribution == nullptr) {
    return std::unexpected(Error(ErrorCode::kResourceExhausted,
                                 "Open PGL: cannot make a distribution"));
  }
  return Distribution(pgl_field, distribution);
}

std::optional<Answer> Distribution::At(
    const math::Pointf<math::World>& position, float choice,
    const math::Directionf<math::World>& toward,
    const math::Point2f<math::UnitSquare>& uniform,
    const std::optional<math::Directionf<math::World>>& normal) {
  auto* const distribution =
      static_cast<PGLSurfaceSamplingDistribution>(handle_.get());
  float rest = choice;
  if (!pglFieldInitSurfaceSamplingDistribution(
          static_cast<PGLField>(field_), distribution,
          {.x = position.x(), .y = position.y(), .z = position.z()}, &rest)) {
    return std::nullopt;
  }
  if (normal.has_value()) {
    pglSurfaceSamplingDistributionApplyCosineProduct(
        distribution, {.x = normal->x(), .y = normal->y(), .z = normal->z()});
  }
  const float density = pglSurfaceSamplingDistributionPDF(
      distribution, {.x = toward.x(), .y = toward.y(), .z = toward.z()});
  pgl_vec3f drawn{};
  const float drawn_density = pglSurfaceSamplingDistributionSamplePDF(
      distribution, {.x = uniform.x(), .y = uniform.y()}, drawn);
  return Answer{
      .density = density,
      .drawn = math::Normalized(
                   math::Vectorf<math::World>(drawn.x, drawn.y, drawn.z))
                   .direction,
      .drawn_density = drawn_density,
  };
}

}  // namespace umbra::base::bridge::openpgl
