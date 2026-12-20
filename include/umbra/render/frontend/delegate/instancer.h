// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Instancing as Hydra 2.0 delivers it, for native instances and
// PointInstancers alike. An instancer prim places its prototypes, which are
// rprims or other instancers. Each prototype stays held once
// (docs/adr/0013-devices-render-from-their-own-memory.md). umbra composes
// nested instancers into one level of instances. This file owns instancing
// in the render delegate. GLOSSARY.md defines prototype and instance.
//
// Instancing. A forest of a million trees need not hold a million trees. It
// holds one tree, the prototype, and a million instances. Each instance is
// only a transform and a few primvars of its own. A device builds the
// prototype's acceleration structure once, and a TLAS over the instances. A
// ray that reaches an instance moves into the prototype's object space by
// the inverse of the instance's transform. There it intersects the one
// prototype. Memory grows with the instances' transforms, not their
// triangles.
//
// Where an instance is. Transforms are affine, for row vectors (see
// include/umbra/base/math/transform.h), so p M₁ M₂ applies M₁ first. An
// instancer places each instance by four per-instance primvars, applied in
// this order:
//
// 1. hydra:instanceTransforms, X;
// 2. instanceScales, S;
// 3. instanceRotations, R, as quaternions;
// 4. instanceTranslations, T.
//
// A quaternion that is not unit length is normalized. A zero quaternion is
// the identity, with a warning. A part the instancer does not give is the
// identity. The instance's placement is
//
//   Mᵢ = X · S · R · T
//
// The instance's object-to-world transform is then
//
//   P · Mᵢ · I · (the same for each instancer above, innermost first)
//
// with P the prototype prim's own transform and I the instancer's.
//
// Nesting. An instancer placed by another instancer is nested. Each
// instance of the outer instancer places every instance of the inner one.
// So a prototype under nested instancers of n₁, n₂, … instances has
// n₁ · n₂ · … instances. Devices take one level of instances. So umbra
// flattens the nesting into one level, and each flat instance carries its
// composed transform.
//
// In which space. P places the prim's object, or its light, in the world,
// as Hydra gives it. P is a transform from the object's space to the world.
// Mᵢ, I and the transforms of the instancers above then move what P placed,
// once per instance, without leaving the world. The spaces between them are
// no coordinate space a value is ever in
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md). So each
// of them is typed from the world to the world. The composition ends in a
// transform from the object's space to the world.
//
// Each of these transforms may move within the shutter. The render delegate
// composes them motion sample by motion sample (see
// include/umbra/render/frontend/delegate/motion.h). An instance's own primvars
// replace its prototype's primvars of the same name. Among instancers, the
// innermost one's primvar wins.

#pragma once

#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/instancer.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/render/frontend/delegate/meters.h"
#include "umbra/render/frontend/delegate/motion.h"
#include "umbra/render/frontend/delegate/motion_samples.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// A transform within the world: an instancer's, an instance's, or a part of
// an instance's placement (see "In which space" above).
using WorldToWorld =
    base::math::Transformd<base::math::World, base::math::World>;

// An instance of a prototype, through every level of instancing above it.
// It places what is in `From`. `From` is the world for an instancer's
// instances. It is the prim's own space once its transform P is composed in.
template <typename From>
struct FlatInstance {
  // The instancers' transforms, composed, one per motion sample, in the
  // stage's units.
  TransformMotion<From, base::math::World> transforms{
      base::math::Transformd<From, base::math::World>(),
  };
  // The instance's own primvars, one value each. The innermost instancer's
  // come first.
  std::vector<scene::Primvar> primvars;
};

// An instancer prim, synced. It holds its transform and its instances'
// transforms, both sampled over the shutter, and its instances' primvars.
// Hydra syncs it, and its parents, under its own lock. The sync happens
// before the first rprim it places reads it.
class InstancerPrim final : public pxr::HdInstancer {
 public:
  // Counts its sync into `counter`. The render delegate chooses `shutter`
  // before the instancer syncs.
  InstancerPrim(pxr::HdSceneDelegate* delegate, const pxr::SdfPath& prim_id,
                SyncCounter& counter,
                const scene::Shutter& shutter UMBRA_LIFETIMEBOUND);

  void Sync(pxr::HdSceneDelegate* delegate,
            pxr::HdRenderParam* UMBRA_NULLABLE render_param,
            pxr::HdDirtyBits* dirty_bits) override;

  // The instances of `prototype` it places, flattened through its parents.
  // `prototype` is an rprim or an instancer. Each parent multiplies them by
  // its own instances. None when the instancer or a parent is invisible.
  [[nodiscard]] std::vector<FlatInstance<base::math::World>> Instances(
      const pxr::SdfPath& prototype) const;

  // Whether Hydra synced it, which happens when an rprim it places syncs.
  // Hydra syncs instancers on demand. An instancer that places nothing
  // visible may never sync.
  [[nodiscard]] bool IsSynced() const { return synced_ == Synced::kSynced; }
  // What sampling did with its motion, once synced. It is kTopologyChanges
  // when the count of instances changes within the shutter. Then every
  // instance is still.
  [[nodiscard]] MotionOutcome motion_outcome() const { return motion_outcome_; }

 private:
  // Whether it has synced once. The first sync alone counts and logs it.
  enum class Synced : std::uint8_t { kNotSynced, kSynced };
  // Its own visibility. An invisible instancer places no instance, and
  // neither do the instancers it places.
  enum class Visibility : std::uint8_t { kVisible, kInvisible };

  // The instance at `index`, of this level alone, in its parent's space. Its
  // transform is Mᵢ · I, and its primvars are those at `index`. The
  // transform is I alone when the placement primvars are too short for
  // `index`.
  [[nodiscard]] FlatInstance<base::math::World> Instance(
      contract::prim::InstanceIndex index) const;
  // The instances of `prototype` at this level alone, in its parent's space,
  // by Hydra's instance indices. None when the instancer is invisible.
  [[nodiscard]] std::vector<FlatInstance<base::math::World>> OwnInstances(
      const pxr::SdfPath& prototype) const;
  // The instancer that places it, or none at the top level.
  [[nodiscard]] const InstancerPrim* UMBRA_NULLABLE Parent() const;
  // The number of instances it places, of all its prototypes.
  [[nodiscard]] contract::prim::InstanceCount CountInstances() const;
  // Samples its transform and those of its instances over the shutter.
  void SampleMotion(pxr::HdSceneDelegate& delegate);

  // Where its first sync is counted. The render delegate owns it, and it
  // outlives the instancer.
  SyncCounter* counter_;
  // The render delegate's shutter, chosen before the instancer syncs.
  const scene::Shutter* shutter_;
  // See IsSynced().
  Synced synced_ = Synced::kNotSynced;
  // See Visibility.
  Visibility visibility_ = Visibility::kVisible;
  // See motion_outcome().
  MotionOutcome motion_outcome_ = MotionOutcome::kSampled;
  // I: its own transform, one per motion sample, in the stage's units. It
  // places its instances in its parent's instances, or in the world.
  TransformMotion<base::math::World, base::math::World> transform_{
      WorldToWorld(),
  };
  // Mᵢ: the transform of each instance, by index, one per motion sample, in
  // the stage's units.
  std::vector<TransformMotion<base::math::World, base::math::World>>
      instance_transforms_;
  // The primvars given per instance. Each holds every instance's value, by
  // instance index. The placement primvars are not among them.
  std::vector<scene::Primvar> primvars_;
};

// The instances of a prim whose own space is `Space`, and what sampling did
// with the prim's own transform.
template <typename Space>
struct Placement {
  // In the stage's units. A prim that is not instanced has one.
  std::vector<FlatInstance<Space>> instances;
  // What sampling did with the prim's own transform P.
  MotionOutcome outcome = MotionOutcome::kSampled;
};

// The instances of the prim at `prim_id`, whose own space is `Space`. They
// are the instances the instancer at `instancer_id` places. An empty
// `instancer_id` gives one instance of the prim's own. Each instance has its
// transform into the world, in the stage's units, sampled over `shutter`. A
// transform that does not move has one sample. Each instance also has its
// own primvars. None when the instancer or a parent is invisible. It syncs
// the instancer and its parents first. It is defined for a mesh's object and
// a light.
template <typename Space>
[[nodiscard]] Placement<Space> PlaceInstances(pxr::HdSceneDelegate& delegate,
                                              const pxr::SdfPath& prim_id,
                                              const pxr::SdfPath& instancer_id,
                                              const scene::Shutter& shutter);

// Whether the host copies of instances keep their primvars. A mesh's do,
// for its materials. A light's do not, since a light has no material to
// read them.
enum class KeepPrimvars : std::uint8_t { kNo, kYes };

// `instances` as host copies hold them. Their transforms are in meters, with
// the translations scaled by `meters_per_unit` (see
// include/umbra/render/frontend/delegate/meters.h). They keep their primvars
// when `primvars` is kYes.
template <typename Space>
[[nodiscard]] std::vector<scene::Placement<Space>> HostInstances(
    std::span<const FlatInstance<Space>> instances,
    MetersPerUnit meters_per_unit, KeepPrimvars primvars) {
  std::vector<scene::Placement<Space>> converted;
  converted.reserve(instances.size());
  for (const FlatInstance<Space>& instance : instances) {
    converted.push_back({
        .to_world =
            TransformsInMeters<Space>(instance.transforms, meters_per_unit),
        .primvars = primvars == KeepPrimvars::kYes
                        ? instance.primvars
                        : std::vector<scene::Primvar>(),
    });
  }
  return converted;
}

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
