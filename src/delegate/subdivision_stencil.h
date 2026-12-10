// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The limit stencil of a point of a face's surface: the weight of each of
// its control points, for its position and its derivatives, through
// OpenSubdiv's Bfr layer. Subdivision surfaces and their limit surface: see
// src/delegate/subdivision.h.

#pragma once

#include <Imath/ImathVec.h>
#include <opensubdiv/bfr/surface.h>
#include <opensubdiv/far/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal::subdivision {

// OpenSubdiv's layers: Bfr evaluates and tessellates one face's limit
// surface, Far holds the cage's topology, Sdc names the schemes and rules.
namespace bfr = ::OpenSubdiv::Bfr;
namespace far = ::OpenSubdiv::Far;

using far::Index;
// The limit surface of one face of the cage, in float: its parameterization
// and how to evaluate it from its control points.
using FaceSurface = bfr::Surface<float>;
// A point (u, v) in a face's parameter domain: the unit square for a quad,
// the unit triangle for a triangle, and sub-squares for an n-sided face.
using Uv = std::array<float, 2>;

// Element `index` of `values`, checked against its bounds.
template <typename T>
const T& ElementOf(std::span<const T> values, std::size_t index) {
  return values.subspan(index, 1).front();
}
// A value of a primvar: at most 16 numbers, those of a 4x4 matrix.
using Value = std::array<float, 16>;

// The limit stencil of a point of a face's surface: the weight of each of
// its control points, for its position and its derivatives. With wᵢ(u, v)
// the weights, S = Σ wᵢ Cᵢ, ∂S/∂u = Σ (∂wᵢ/∂u) Cᵢ and ∂S/∂v likewise, for
// any data Cᵢ given per control point. Evaluated once per (u, v), it serves
// the points at the frame, at every motion sample and every primvar given
// per point. Its vectors are reused from face to face.
class Stencil {
 public:
  // Takes the control points of `surface`: the indices, into the cage's
  // points or a channel's values, of the points its limit depends on.
  void Bind(const FaceSurface& surface) {
    const auto count = static_cast<std::size_t>(surface.GetNumControlPoints());
    controls_.resize(count);
    position_.resize(count);
    du_.resize(count);
    dv_.resize(count);
    static_cast<void>(surface.GetControlPointIndices(controls_.data()));
  }

  // Evaluates the stencil of the bound `surface` at `parameter`: the weights
  // wᵢ, ∂wᵢ/∂u and ∂wᵢ/∂v at that (u, v).
  void At(const FaceSurface& surface, const Uv& parameter) {
    static_cast<void>(surface.EvaluateStencil(
        parameter.data(), position_.data(), du_.data(), dv_.data()));
  }

  // The point of the limit surface over `points`, S = Σ wᵢ Cᵢ, in the
  // points' space and units.
  [[nodiscard]] device::Float3 Position(
      std::span<const device::Float3> points) const {
    return {
        .value =
            math::Pointf<math::Object>::FromImath(Weigh(position_, points)),
        .padding = 0.0F,
    };
  }

  // The unit normal, from the derivatives over `points`:
  // ∂S/∂u × ∂S/∂v normalized, on the front side for counterclockwise
  // (u, v). Not finite where the surface is degenerate, both derivatives
  // parallel or zero.
  [[nodiscard]] Imath::V3f Normal(
      std::span<const device::Float3> points) const {
    return Weigh(du_, points).cross(Weigh(dv_, points)).normalized();
  }

  // The weighted sum of `values`, `components` numbers per control point,
  // by the position weights: its first `components` numbers, the rest 0.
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
  // The weighted sum of the control points of `points` by `weights`: the
  // position weights or one of the derivatives'.
  [[nodiscard]] Imath::V3f Weigh(const std::vector<float>& weights,
                                 std::span<const device::Float3> points) const {
    Imath::V3f sum(0.0F);
    for (std::size_t control = 0; control < controls_.size(); ++control) {
      const float weight = weights.at(control);
      const Imath::V3f point =
          ElementOf(points, static_cast<std::size_t>(controls_.at(control)))
              .value.ToImath();
      sum.x += weight * point.x;
      sum.y += weight * point.y;
      sum.z += weight * point.z;
    }
    return sum;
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

}  // namespace umbra::delegate::internal::subdivision

UMBRA_ASSUME_NONNULL_END
