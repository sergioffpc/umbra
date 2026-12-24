// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The limit stencil of one point of a face's limit surface, as OpenSubdiv's Bfr
// layer computes it. The stencil says how much each control point counts in the
// point's position, and in its two tangents. Limit surfaces and their stencils
// are explained in include/umbra/render/frontend/subdivision/subdivision.h.

#pragma once

#include <opensubdiv/bfr/surface.h>
#include <opensubdiv/far/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::subdivision {

// OpenSubdiv's layers that umbra uses:
// - Bfr evaluates the limit surface of one face, and cuts it into triangles;
// - Far holds the cage's topology;
// - Sdc names the schemes and rules.
namespace bfr = ::OpenSubdiv::Bfr;
namespace far = ::OpenSubdiv::Far;

using far::Index;
// The limit surface of one face of the cage, in float. It holds the face's
// parameterization, which says what (u, v) means on the face, and how to
// evaluate the surface from its control points.
using FaceSurface = bfr::Surface<float>;
// The two numbers (u, v) that name a point of a face. Which values they take
// depends on how the scheme splits the face:
// - for a quad of Catmull-Clark or bilinear, u and v go from 0 to 1 each;
// - for a triangle of Loop, u + v is at most 1 too;
// - any other face is a set of quads, one per corner, and each has a square
//   of (u, v) of its own.
using Uv = std::array<float, 2>;

// Element `index` of `values`, checked against its bounds.
template <typename T>
const T& ElementOf(std::span<const T> values, std::size_t index) {
  return values.subspan(index, 1).front();
}
// A value of a primvar: at most 16 numbers, as many as a 4 × 4 matrix has.
using Value = std::array<float, 16>;

// The limit stencil of a point of a face's surface: three weights for each
// control point. One is for the point's position S. The other two are for its
// tangents ∂S/∂u and ∂S/∂v, the ways the point moves as u or v grows.
//
// The stencil is evaluated once per (u, v). It then serves the points at the
// frame, at every motion sample, and every primvar given per point. Its
// vectors are reused from face to face. With wᵢ(u, v) the weights, and Cᵢ
// what each control point holds:
//
//   S = Σ wᵢ · Cᵢ,   ∂S/∂u = Σ (∂wᵢ/∂u) · Cᵢ,   ∂S/∂v = Σ (∂wᵢ/∂v) · Cᵢ
class Stencil {
 public:
  // Takes the control points of `surface`: the points its limit depends on.
  // They are indices into the cage's points or a channel's values.
  void Bind(const FaceSurface& surface) {
    const auto count = static_cast<std::size_t>(surface.GetNumControlPoints());
    controls_.resize(count);
    position_.resize(count);
    du_.resize(count);
    dv_.resize(count);
    static_cast<void>(surface.GetControlPointIndices(controls_.data()));
  }

  // Evaluates the stencil of the bound `surface` at `parameter`. It finds the
  // weights wᵢ, ∂wᵢ/∂u and ∂wᵢ/∂v at that (u, v).
  void At(const FaceSurface& surface, const Uv& parameter) {
    static_cast<void>(surface.EvaluateStencil(
        parameter.data(), position_.data(), du_.data(), dv_.data()));
  }

  // The point of the limit surface over `points`, S = Σ wᵢ · Cᵢ, in the
  // points' space and units.
  [[nodiscard]] contract::prim::Float3 Position(
      std::span<const contract::prim::Float3> points) const {
    return {
        .value =
            base::math::Pointf<base::math::Object>() + Weigh(position_, points),
        .padding = 0.0F,
    };
  }

  // The unit normal of the limit surface over `points`: ∂S/∂u × ∂S/∂v,
  // brought to length 1. It points to the side from which u and v turn
  // counterclockwise, the front. Where the two tangents are parallel or zero,
  // as where the surface shrinks to a line, there is no normal, and the
  // result is the zero vector. So the type is a vector, and not a normal.
  [[nodiscard]] base::math::Vectorf<base::math::Object> Normal(
      std::span<const contract::prim::Float3> points) const {
    const base::math::Vectorf<base::math::Object> cross =
        Cross(Weigh(du_, points), Weigh(dv_, points));
    return cross == base::math::Vectorf<base::math::Object>()
               ? cross
               : base::math::Normalf<base::math::Object>::Along(cross)
                     .AsVector();
  }

  // The weighted sum of `values` by the position weights, `components`
  // numbers per control point. The sum fills the first `components` numbers,
  // and the rest are 0.
  [[nodiscard]] Value Weigh(std::span<const float> values,
                            std::uint32_t components) const {
    Value sum{};
    for (std::size_t component = 0; component < components; ++component) {
      for (std::size_t control = 0; control < controls_.size(); ++control) {
        const auto value =
            (static_cast<std::size_t>(controls_.at(control)) * components) +
            component;
        sum.at(component) += position_.at(control) * ElementOf(values, value);
      }
    }
    return sum;
  }

 private:
  // The weighted sum of the control points of `points` by `weights`, as
  // their offsets from the origin. The position weights add up to 1, and
  // give the offset of the limit point. The weights of ∂S/∂u add up to 0, so
  // the origin cancels out and the sum is a move along the surface, a
  // tangent. So do those of ∂S/∂v.
  [[nodiscard]] base::math::Vectorf<base::math::Object> Weigh(
      const std::vector<float>& weights,
      std::span<const contract::prim::Float3> points) const {
    float x_sum = 0.0F;
    float y_sum = 0.0F;
    float z_sum = 0.0F;
    for (std::size_t control = 0; control < controls_.size(); ++control) {
      const float weight = weights.at(control);
      const base::math::Pointf<base::math::Object>& point =
          ElementOf(points, static_cast<std::size_t>(controls_.at(control)))
              .value;
      x_sum += weight * point.x();
      y_sum += weight * point.y();
      z_sum += weight * point.z();
    }
    return {x_sum, y_sum, z_sum};
  }

  // The control points' indices.
  std::vector<Index> controls_;
  // wᵢ, per control point.
  std::vector<float> position_;
  // ∂wᵢ/∂u, per control point.
  std::vector<float> du_;
  // ∂wᵢ/∂v, per control point.
  std::vector<float> dv_;
};

}  // namespace umbra::render::frontend::subdivision

UMBRA_ASSUME_NONNULL_END
