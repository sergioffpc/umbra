// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Motion within the shutter (docs/adr/0012-umbra-is-a-hydra-renderer.md):
// the samples Hydra gives of a transform or of points, those within the
// shutter and those that bracket it, resampled to equally spaced times over
// the shutter, as the host copies hold them. Transforms are converted to
// umbra's, typed by the spaces they join, as Hydra gives them
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
//
// Motion blur. A real camera's sensor gathers light for as long as its
// shutter is open, so an object that moves meanwhile smears across the
// image. A pixel's value is then the time average of the radiance
// (the flux a ray carries per unit projected area and solid angle, in
// W/(m²·sr); see src/delegate/light.h) reaching it, I = (1 / (t₁ − t₀)) ∫ L(t)
// dt over [t₀, t₁], the shutter (see
// include/umbra/device/frame_parameters.h), with t in frames relative to
// the frame and L the radiance the pixel would see were the stage frozen
// at t. A renderer estimates the integral by Monte Carlo (see
// include/umbra/device/sampler.h): each camera ray carries a time drawn
// within the shutter, and traces the render data as it stands at that
// time (see include/umbra/device/camera_rays.h). The render data must
// then hold every time within the shutter, not only the frame.
//
// Motion samples. USD authors values at time samples of its own choosing;
// Hydra gives those within the shutter and those just outside that bracket
// it. umbra turns them into motion samples: values at n equally spaced times
// tᵢ = t₀ + i (t₁ − t₀) / (n − 1), i = 0 … n − 1, which Embree and OptiX
// take as they are, and between which a device interpolates at a ray's time.
// How n is chosen and how a value is read at tᵢ: see
// src/delegate/motion_samples.h.
//
// Interpolating transforms. Points move along straight lines between
// samples, so they blend linearly. A transform does not: blending two
// rotation matrices element by element gives a matrix that is no longer a
// rotation, and a spinning object shrinks halfway through its turn (the
// average of the rotations by 0 and by π about z is diag(0, 0, 1), which
// flattens the object onto the axis). umbra therefore
// splits each affine transform M (for row vectors, see
// include/umbra/math/transform.h) into its parts,
//
//   M = [ S R  0 ]
//       [  t   1 ],
//
// with S a symmetric 3×3 stretch (scale and shear, unitless), R a rotation
// and t the translation, a length (see src/delegate/meters.h):
// a point p maps to p S R + t, stretched, then rotated, then moved. The
// factoring M₃ = S R of the 3×3 linear part is its polar decomposition,
// which picks the orthogonal matrix closest to M₃: a rotation when
// det M₃ > 0, but a reflection (determinant −1) when det M₃ < 0, a
// transform that mirrors. umbra then negates that matrix, which makes it a
// rotation, and S = M₃ Rᵀ takes the −1: the mirror is blended as part of
// the stretch. Between two transforms, at a
// weight w ∈ [0, 1] from the first, umbra blends S and t linearly and R by
// spherical linear interpolation (slerp) of its unit quaternion q:
//
//   slerp(q₀, q₁; w) = (sin((1 − w) Ω) q₀ + sin(w Ω) q₁) / sin Ω,
//   cos Ω = q₀ · q₁,
//
// which turns at a constant angular rate along the great arc between them.
// q and −q are the same rotation, so q₁ is negated first when q₀ · q₁ < 0,
// for the shorter of the two arcs. A transform whose linear part is
// singular (determinant near 0, a scale of zero along some axis) has no
// polar decomposition; it blends element by element.
//
// Sources:
// - Ken Shoemake, "Animating Rotation with Quaternion Curves", Computer
//   Graphics 19(3) (Proceedings of SIGGRAPH 85), 1985,
//   doi:10.1145/325165.325242; slerp.
// - Ken Shoemake and Tom Duff, "Matrix Animation and Polar Decomposition",
//   Graphics Interface, 1992; interpolating the polar decomposition's
//   stretch and rotation apart.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/timeSampleArray.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <ranges>
#include <vector>

#include "host_copy.h"
#include "motion_samples.h"
#include "umbra/core/safety.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The transform `weight` of the way from `start` to `end`, weight from 0 (at
// `start`) to 1 (at `end`), interpolated as stretch (scale with shear),
// rotation and translation: the stretch and translation linearly and the
// rotation by slerp along the shortest arc, as the description above says.
// Linear per element when either is singular. Equal transforms return
// `start` exactly, so a still transform stays bit for bit what Hydra gave.
// Defined for the transforms the delegate samples: an object's, a light's
// and a camera's into the world, and an instancer's within it.
template <typename From, typename To>
[[nodiscard]] math::Transformd<From, To> BlendTransforms(
    const math::Transformd<From, To>& start,
    const math::Transformd<From, To>& end, double weight);

// Each transform of `start` blended with that of `end` by BlendTransforms:
// an instancer's per-instance parts (transforms, scales, rotations or
// translations, each as a matrix) between two of Hydra's samples. Only the
// first min(start.size(), end.size()) are blended: arrays whose sizes
// differ have a changing count of instances, which the caller reports.
// Defined for an instancer's parts, within the world.
template <typename From, typename To>
[[nodiscard]] std::vector<math::Transformd<From, To>> BlendTransformArrays(
    const std::vector<math::Transformd<From, To>>& start,
    const std::vector<math::Transformd<From, To>>& end, double weight);

// The points `weight` of the way from `start` to `end`, linearly, in float:
// each point moves along a straight line. `start` and `end` are as long as
// each other; were they not, the result is as long as the shorter.
[[nodiscard]] std::vector<math::Pointf<math::Object>> BlendPoints(
    const std::vector<math::Pointf<math::Object>>& start,
    const std::vector<math::Pointf<math::Object>>& end, double weight);

// A transform's motion samples, equally spaced over the shutter, the first
// at its open and the last at its close: one, at the frame, when it does not
// move or there is no motion blur. Never empty once sampled.
template <typename From, typename To>
using TransformMotion = std::vector<math::Transformd<From, To>>;

// `inner` placed by `outer`, sample by sample: inner × outer, since row
// vectors apply the inner transform first. Both span the same shutter; the
// one with fewer samples is first resampled to the count of the other by
// BlendTransforms, so that sample i of each is at the same time. A nested
// instancer composes its instances' motion with its parent's this way, and
// a prim its own with its instances'. Defined for an object or a light
// placed by its instances, and for an instancer's instances placed by
// their parents, all into the world.
template <typename From, typename Between, typename To>
[[nodiscard]] TransformMotion<From, To> ComposeMotion(
    const TransformMotion<From, Between>& inner,
    const TransformMotion<Between, To>& outer);

// The samples of a Hydra time sample array: its first `count` times and
// values, copied out of its fixed-capacity storage.
template <typename T>
TimedSamples<T> FromArray(
    const pxr::HdTimeSampleArray<T, kMaxMotionSamples>& sampled) {
  TimedSamples<T> samples;
  samples.times.reserve(sampled.count);
  samples.values.reserve(sampled.count);
  for (const auto& [time, value] :
       std::views::zip(sampled.times, sampled.values) |
           std::views::take(sampled.count)) {
    samples.times.push_back(time);
    samples.values.push_back(value);
  }
  return samples;
}

// The samples Hydra gives of the transform of the prim at `prim_id` over
// `shutter`: those within it and those that bracket it, in the stage's
// units, as transforms from `From` to `To`. `frame`, its transform at the
// frame, alone at time 0 when the shutter spans no interval or Hydra gives
// none.
template <typename From, typename To>
[[nodiscard]] TimedSamples<math::Transformd<From, To>> SampleTransform(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const math::Transformd<From, To>& frame, const host::Shutter& shutter);

// The samples Hydra gives of the primvar `name` of the prim at `prim_id` over
// `shutter`, which spans an interval: those within it and those that
// bracket it, as untyped values; none when it has no such primvar.
[[nodiscard]] TimedSamples<pxr::VtValue> SamplePrimvar(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const pxr::TfToken& name, const host::Shutter& shutter);

// A transform's motion samples, and what sampling did.
template <typename From, typename To>
struct SampledTransform {
  // Never empty: the transform at the frame alone when it does not move.
  TransformMotion<From, To> motion;
  // Whether the samples had to be resampled down; reported as a warning.
  MotionOutcome outcome = MotionOutcome::kSampled;
};

// The motion samples of a transform sampled at `samples` over `shutter`, as
// many as CountMotionSamples gives and read between `samples` by
// BlendTransforms: `frame`, its value at the frame, alone when there is no
// motion blur or it does not move.
template <typename From, typename To>
[[nodiscard]] SampledTransform<From, To> ResampleTransform(
    const TimedSamples<math::Transformd<From, To>>& samples,
    const math::Transformd<From, To>& frame, const host::Shutter& shutter);

// The motion samples of the transform of the prim at `prim_id` over
// `shutter`, in the stage's units: SampleTransform, then ResampleTransform.
// Its transform at the frame alone when there is no motion blur or it does
// not move. Hydra gives a prim's transform as the one that places its
// object, or its light, in the world.
template <typename Space>
[[nodiscard]] SampledTransform<Space, math::World> SampleTransformMotion(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const host::Shutter& shutter);

// The transform whose motion samples, equally spaced over `shutter`, are
// `motion`, at the frame (time 0): blended by BlendTransforms between the
// samples that bracket it, the one at the end of the shutter nearest to the
// frame when the shutter does not span it; the identity when there is none.
// What needs one transform rather than its motion uses it, such as a
// light's inclination for its tilt factor.
template <typename From, typename To>
[[nodiscard]] math::Transformd<From, To> TransformAtFrame(
    const TransformMotion<From, To>& motion, const host::Shutter& shutter);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
