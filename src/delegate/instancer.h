// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Instancing as Hydra 2.0 delivers it, native instances and PointInstancers
// alike: instancer prims, which place their prototypes, rprims or other
// instancers. The prototypes stay held once
// (docs/adr/0013-devices-render-from-their-own-memory.md); nested instancers
// are composed into one level of instances of them.
//
// Instancing. A forest of a million trees need not hold a million trees: it
// holds one tree, the prototype, and a million instances, each only a
// transform and a few primvars of its own. A device builds the prototype's
// acceleration structure once and a top-level structure over the instances;
// a ray reaching an instance is carried into the prototype's object space by
// the inverse of the instance's transform, and intersects the one prototype
// there. Memory grows with the instances' transforms, not their triangles.
//
// Where an instance is. Transforms are affine, for row vectors (see
// include/umbra/math/transform.h), so p M₁ M₂ applies M₁ first. An
// instancer gives each of its instances a placement from its per-instance
// primvars, hydra:instanceTransforms, instanceScales, instanceRotations
// (quaternions, made unit length when they are not; a zero one is the
// identity, with a warning) and instanceTranslations, applied in that
// order:
//
//   Mᵢ = X · S · R · T,
//
// with X the instance's transform, S its scale, R its rotation and T its
// translation, each the identity when the instancer does not give it. The
// instance's object-to-world transform is then
//
//   P · Mᵢ · I · (the same for each instancer above, innermost first),
//
// with P the prototype prim's own transform and I the instancer's. An
// instancer placed by another instancer is nested: each instance of the
// outer places every instance of the inner, so a prototype under nested
// instancers of n₁, n₂, … instances has n₁ · n₂ · … of them. umbra flattens
// the nesting into one level, each flat instance with its composed
// transform, since devices take one level of instances.
//
// In which space. P places the prim's object, or its light, in the world,
// as Hydra gives it: a transform from the object's space to the world. Mᵢ,
// I and those of the instancers above then move what P placed, as many
// times as there are instances, without leaving the world: the spaces
// between them are no coordinate space a value is ever in
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md), so
// each is typed from the world to the world, and the composition ends in a
// transform from the object's space to the world.
//
// Each of these transforms may move within the shutter, and they are
// composed motion sample by motion sample: see src/delegate/motion.h. An
// instance's own primvars take the place of its prototype's of the same
// name, the innermost instancer's winning. Prototypes and instances in
// umbra's domain: see GLOSSARY.md.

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

#include "host_copy.h"
#include "meters.h"
#include "motion.h"
#include "motion_samples.h"
#include "sync_counter.h"
#include "umbra/core/safety.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// A transform within the world: an instancer's, an instance's, or a part
// of an instance's placement (see "In which space" above).
using WorldToWorld = math::Transformd<math::World, math::World>;

// An instance of a prototype, through every level of instancing above it,
// placing what is in `From`: the world, for an instancer's instances, or
// the prim's own space once its transform P is composed in.
template <typename From>
struct FlatInstance {
  // In the stage's units, one per motion sample: those of the instancers,
  // composed.
  TransformMotion<From, math::World> transforms{
      math::Transformd<From, math::World>(),
  };
  // Its own primvars, one value each: the innermost instancer's first.
  std::vector<host::Primvar> primvars;
};

// An instancer prim, synced: its transform, those of its instances, both
// sampled over the shutter, and their primvars. Hydra syncs it, under its
// own lock, before the first rprim it places reads it; its parents too.
class InstancerPrim final : public pxr::HdInstancer {
 public:
  // Counts its sync into `counter`. `shutter` is chosen before it syncs.
  InstancerPrim(pxr::HdSceneDelegate* delegate, const pxr::SdfPath& prim_id,
                SyncCounter& counter,
                const host::Shutter& shutter UMBRA_LIFETIMEBOUND);

  void Sync(pxr::HdSceneDelegate* delegate,
            pxr::HdRenderParam* UMBRA_NULLABLE render_param,
            pxr::HdDirtyBits* dirty_bits) override;

  // The instances it places of `prototype`, an rprim or an instancer,
  // flattened through its parents: one for each instance of each parent.
  // None when it or a parent is invisible.
  [[nodiscard]] std::vector<FlatInstance<math::World>> Instances(
      const pxr::SdfPath& prototype) const;

  // Whether Hydra synced it: whether an rprim it places was synced. Hydra
  // syncs instancers on demand, so one placing nothing visible may never
  // sync.
  [[nodiscard]] bool IsSynced() const { return synced_ == Synced::kSynced; }
  // What sampling did with its motion, once synced: kTopologyChanges when
  // its count of instances changes within the shutter, which stills all of
  // them.
  [[nodiscard]] MotionOutcome motion_outcome() const { return motion_outcome_; }

 private:
  // Whether it has synced once, which counts it and logs it the first
  // time only.
  enum class Synced : std::uint8_t { kNotSynced, kSynced };
  // Its own visibility: an invisible instancer places no instance, nor do
  // the instancers it places.
  enum class Visibility : std::uint8_t { kVisible, kInvisible };

  // The instance at `index`, of this level alone, in its parent's space:
  // Mᵢ · I, and its primvars at `index`. Only I when its placement primvars
  // are too short for `index`.
  [[nodiscard]] FlatInstance<math::World> Instance(std::size_t index) const;
  // The instances of this level alone of `prototype`, in its parent's space,
  // by Hydra's instance indices; none when it is invisible.
  [[nodiscard]] std::vector<FlatInstance<math::World>> OwnInstances(
      const pxr::SdfPath& prototype) const;
  // The instancer that places it, or none at the top level.
  [[nodiscard]] const InstancerPrim* UMBRA_NULLABLE Parent() const;
  // The number of instances it places, of all its prototypes.
  [[nodiscard]] std::size_t CountInstances() const;
  // Samples its transform and those of its instances over the shutter.
  void SampleMotion(pxr::HdSceneDelegate& delegate);

  // Where its first sync is counted; the delegate's, which outlives it.
  SyncCounter* counter_;
  // The delegate's shutter, chosen before it syncs.
  const host::Shutter* shutter_;
  // See IsSynced().
  Synced synced_ = Synced::kNotSynced;
  // See Visibility.
  Visibility visibility_ = Visibility::kVisible;
  // See motion_outcome().
  MotionOutcome motion_outcome_ = MotionOutcome::kSampled;
  // I: its own transform, which places its instances in its parent's
  // instances or in the world, in the stage's units, one per motion sample.
  TransformMotion<math::World, math::World> transform_{WorldToWorld()};
  // Mᵢ: the transform of each instance, by index, one per motion sample, in
  // the stage's units.
  std::vector<TransformMotion<math::World, math::World>> instance_transforms_;
  // The primvars given per instance, every instance's value in each, by
  // instance index; the placement primvars are not among them.
  std::vector<host::Primvar> primvars_;
};

// The instances of a prim whose own space is `Space`, and what sampling did
// with its own transform.
template <typename Space>
struct Placement {
  // In the stage's units; one when not instanced.
  std::vector<FlatInstance<Space>> instances;
  // What sampling the prim's own transform P did.
  MotionOutcome outcome = MotionOutcome::kSampled;
};

// The instances of the prim at `prim_id`, whose own space is `Space`, those
// the instancer at `instancer_id` places, or one of its own when
// `instancer_id` is empty, each with its transform into the world, in scene
// units, sampled over `shutter` (one sample when it does not move), and its
// own primvars. None when the instancer or a parent is invisible. Syncs the
// instancer and its parents first. Defined for a mesh's object and a
// light.
template <typename Space>
[[nodiscard]] Placement<Space> PlaceInstances(pxr::HdSceneDelegate& delegate,
                                              const pxr::SdfPath& prim_id,
                                              const pxr::SdfPath& instancer_id,
                                              const host::Shutter& shutter);

// Whether the host copies of instances keep their primvars: a mesh's do,
// for its materials; a light's do not, having no material to read them.
enum class KeepPrimvars : std::uint8_t { kNo, kYes };

// `instances` as host copies hold them: their transforms in meters, their
// translations scaled by `meters_per_unit` (see src/delegate/meters.h), and
// their primvars when `primvars` is kYes.
template <typename Space>
[[nodiscard]] std::vector<host::Placement<Space>> HostInstances(
    std::span<const FlatInstance<Space>> instances, double meters_per_unit,
    KeepPrimvars primvars) {
  std::vector<host::Placement<Space>> converted;
  converted.reserve(instances.size());
  for (const FlatInstance<Space>& instance : instances) {
    converted.push_back({
        .to_world =
            TransformsInMeters<Space>(instance.transforms, meters_per_unit),
        .primvars = primvars == KeepPrimvars::kYes
                        ? instance.primvars
                        : std::vector<host::Primvar>(),
    });
  }
  return converted;
}

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
