// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Motion within the shutter, as the host copies hold it
// (docs/adr/0012-umbra-is-a-hydra-renderer.md). This file reads the samples
// Hydra gives of a transform or of points, and resamples them to equally
// spaced times over the shutter. It converts each transform to umbra's,
// typed by the spaces it joins
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md). This
// file owns motion blur and the blend of transforms.
//
// Motion blur. A real camera's sensor gathers light while its shutter is
// open. An object that moves meanwhile smears across the image. A pixel's
// value is then the time average of the radiance L that reaches it.
// Radiance is the flux a ray carries per unit projected area and solid
// angle, in W/(m²·sr) (see include/umbra/render/frontend/delegate/light.h).
// Over the shutter [t₀, t₁]
// (include/umbra/contract/product/frame_parameters.h), the pixel's value is
//
//   I = (1 / (t₁ − t₀)) · ∫ L(t) dt
//
// with t in frames relative to the frame. L(t) is the radiance the pixel
// would see if the stage were frozen at t.
//
// A renderer estimates the integral by Monte Carlo
// (include/umbra/render/backend/sampler/sampler.h). Each camera ray carries a
// time drawn within the shutter. The ray traces the render data as it stands at
// that time (include/umbra/render/backend/camera/camera_rays.h). So the render
// data holds every time within the shutter, not only the frame.
//
// Motion samples. USD authors values at times of its own choosing. Hydra
// gives the times within the shutter, and the two just outside that bracket
// it. umbra turns them into motion samples: values at n equally spaced
// times,
//
//   tᵢ = t₀ + i·(t₁ − t₀) / (n − 1),   i = 0 … n − 1
//
// Embree and OptiX take these samples as they are. A device interpolates
// between them at a ray's time.
// include/umbra/render/frontend/delegate/motion_samples.h says how umbra
// chooses n and reads a value at tᵢ.
//
// Interpolating transforms. Points move along straight lines between
// samples, so they blend linearly. A transform does not. Two rotation
// matrices blended element by element give a matrix that is no longer a
// rotation. A spinning object then shrinks halfway through its turn. For
// example, the average of the rotations by 0 and by π about z is
// diag(0, 0, 1), which flattens the object onto the axis.
//
// So umbra splits each affine transform by its polar decomposition into
// three parts:
//
// - a symmetric stretch S, the scale and shear, unitless;
// - a rotation R;
// - a translation t, a length (see
//   include/umbra/render/frontend/delegate/meters.h).
//
// include/umbra/base/math/decomposition.h owns the decomposition. It also says
// how a mirror and a singular transform are handled. Between two
// transforms, at a weight w ∈ [0, 1] from the first, umbra blends S and t
// linearly. It blends R by spherical linear interpolation, slerp
// (include/umbra/base/math/rotation.h). Slerp turns at a constant angular rate
// along the shorter great arc between the two rotations. Blending the
// stretch and the rotation apart is Shoemake and Duff's method, which
// include/umbra/base/math/decomposition.h cites.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/timeSampleArray.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <ranges>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/render/frontend/delegate/motion_samples.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// The transform `weight` of the way from `start` to `end`. `weight` runs
// from 0, at `start`, to 1, at `end`. The stretch and translation blend
// linearly, and the rotation by slerp along the shortest arc. When either
// transform is singular, the blend is linear per element. Equal transforms
// return `start` exactly, so a still transform stays what Hydra gave. It is
// defined for the transforms the render delegate samples. Those are an
// object's, a light's and a camera's into the world, and an instancer's
// within it.
template <typename From, typename To>
[[nodiscard]] base::math::Transformd<From, To> BlendTransforms(
    const base::math::Transformd<From, To>& start,
    const base::math::Transformd<From, To>& end, double weight);

// Each transform of `start` blended with that of `end` by BlendTransforms.
// The arrays are an instancer's per-instance parts, at two of Hydra's
// samples. A part is a transform, scale, rotation or translation, each as a
// matrix. Only the first min(start.size(), end.size()) are blended. Arrays
// of different sizes mean the count of instances changes, which the caller
// reports. It is defined for an instancer's parts, within the world.
template <typename From, typename To>
[[nodiscard]] std::vector<base::math::Transformd<From, To>>
BlendTransformArrays(const std::vector<base::math::Transformd<From, To>>& start,
                     const std::vector<base::math::Transformd<From, To>>& end,
                     double weight);

// The points `weight` of the way from `start` to `end`, blended linearly in
// float. Each point moves along a straight line. `start` and `end` have the
// same length. If they did not, the result would be as long as the shorter.
[[nodiscard]] std::vector<base::math::Pointf<base::math::Object>> BlendPoints(
    const std::vector<base::math::Pointf<base::math::Object>>& start,
    const std::vector<base::math::Pointf<base::math::Object>>& end,
    double weight);

// A transform's motion samples, equally spaced over the shutter. The first
// is at the shutter's open and the last at its close. A transform that does
// not move, or a frame without motion blur, has one sample, at the frame.
// It is never empty once sampled.
template <typename From, typename To>
using TransformMotion = std::vector<base::math::Transformd<From, To>>;

// `inner` placed by `outer`, sample by sample: inner · outer. Row vectors
// apply the inner transform first. Both motions span the same shutter.
// ComposeMotion first resamples the one with fewer samples to the count of
// the other, by BlendTransforms. Sample i of each is then at the same time.
// A nested instancer composes its instances' motion with its parent's this
// way. A prim composes its own motion with its instances' the same way. It
// is defined for an object or a light placed by its instances. It is also
// defined for an instancer's instances placed by their parents. All map
// into the world.
template <typename From, typename Between, typename To>
[[nodiscard]] TransformMotion<From, To> ComposeMotion(
    const TransformMotion<From, Between>& inner,
    const TransformMotion<Between, To>& outer);

// The samples of a Hydra time sample array: its first `count` times and
// values, copied out of the array's fixed-capacity storage.
template <typename T>
TimedSamples<T> FromArray(
    const pxr::HdTimeSampleArray<T, kMaxMotionSamples.Value()>& sampled) {
  TimedSamples<T> samples;
  samples.times.reserve(sampled.count);
  samples.values.reserve(sampled.count);
  for (const auto& [time, value] :
       std::views::zip(sampled.times, sampled.values) |
           std::views::take(sampled.count)) {
    samples.times.push_back(FrameOffsetOf(time));
    samples.values.push_back(value);
  }
  return samples;
}

// The samples Hydra gives of the transform of the prim at `prim_id` over
// `shutter`. They are the samples within the shutter and the two that
// bracket it. They are in the stage's units, as transforms from `From` to
// `To`. The result is `frame`, the transform at the frame, alone at time 0,
// in two cases: the shutter spans no interval, or Hydra gives no samples.
template <typename From, typename To>
[[nodiscard]] TimedSamples<base::math::Transformd<From, To>> SampleTransform(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const base::math::Transformd<From, To>& frame,
    const scene::Shutter& shutter);

// The samples Hydra gives of the primvar `name` of the prim at `prim_id`
// over `shutter`, as untyped values. `shutter` spans an interval. The
// samples are those within it and the two that bracket it. A prim without
// that primvar gives none.
[[nodiscard]] TimedSamples<pxr::VtValue> SamplePrimvar(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const pxr::TfToken& name, const scene::Shutter& shutter);

// A transform's motion samples, and what sampling did.
template <typename From, typename To>
struct SampledTransform {
  // Never empty. It holds the transform at the frame alone when the
  // transform does not move.
  TransformMotion<From, To> motion;
  // Whether sampling resampled the samples down. A warning reports it.
  MotionOutcome outcome = MotionOutcome::kSampled;
};

// The motion samples of a transform sampled at `samples` over `shutter`.
// CountMotionSamples gives their count. BlendTransforms reads each between
// `samples`. The result is `frame`, the value at the frame, alone when there
// is no motion blur or the transform does not move.
template <typename From, typename To>
[[nodiscard]] SampledTransform<From, To> ResampleTransform(
    const TimedSamples<base::math::Transformd<From, To>>& samples,
    const base::math::Transformd<From, To>& frame,
    const scene::Shutter& shutter);

// The motion samples of the transform of the prim at `prim_id` over
// `shutter`, in the stage's units. It runs SampleTransform, then
// ResampleTransform. The result is the transform at the frame alone when
// there is no motion blur or the prim does not move. Hydra gives a prim's
// transform as the one that places its object, or its light, in the world.
template <typename Space>
[[nodiscard]] SampledTransform<Space, base::math::World> SampleTransformMotion(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const scene::Shutter& shutter);

// The transform at the frame, time 0, of the motion `motion`. `motion` holds
// samples equally spaced over `shutter`. BlendTransforms blends the two
// samples that bracket the frame. When the shutter does not span the frame,
// the result is the sample at the nearest end. An empty `motion` gives the
// identity. Code that needs one transform rather than a motion uses it, such
// as a light's inclination for its tilt factor.
template <typename From, typename To>
[[nodiscard]] base::math::Transformd<From, To> TransformAtFrame(
    const TransformMotion<From, To>& motion, const scene::Shutter& shutter);

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
