// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Instancing: one mesh or light, shown in many places. This file owns what a
// prototype and an instance are, and where an instance is.
//
// The problem. A forest has a million trees. If each were a mesh of its own,
// the points of a million trees would have to fit in memory, and no machine has
// room for them. Yet most of the trees are the same tree, moved and turned.
//
// The solution. The tree is held once, as the prototype. Each place it is shown
// in is an instance: a transform (include/umbra/base/math/transform.h), and a
// few values of its own, such as a color.
//
//    prototype               instances
//                       ┌─ transform 0 ─▶ a tree here
//    one tree  ─────────┼─ transform 1 ─▶ a taller one there
//                       └─ transform 2 ─▶ one turned around
//                          ...
//
// A device builds the search structure of the tree once, and a small one over
// the instances (include/umbra/device/memory/accel_update.h). When a ray
// reaches an instance, the instance's transform is undone on the ray. The ray
// is then in the prototype's own space, and is tested against the one tree. So
// a million more trees cost a million transforms, and no more triangles.
//
// Instancers. In Hydra, an instancer is a prim that places its prototypes.
// Those are rprims, lights or other instancers. USD has two ways to ask for
// instances, and both reach umbra as instancers: prims that are marked as
// copies of each other, and the PointInstancer, which lists the places of many.
//
// Where an instance is. An instancer gives up to four values for each instance.
// They apply to the prototype in this order:
//
// 1. hydra:instanceTransforms, X, any transform;
// 2. hydra:instanceScales, S, a factor for each axis;
// 3. hydra:instanceRotations, R, a turn, as a quaternion
//    (include/umbra/base/math/rotation.h);
// 4. hydra:instanceTranslations, T, a move.
//
// A value that the instancer does not give changes nothing. A quaternion is
// scaled to length 1, and one of all zeros stands for no turn, with a warning.
// The whole way from the prototype to the world is
//
//   P · X · S · R · T · I
//
// where P is the prototype's own transform and I the instancer's. The leftmost
// applies first. A tree of 5 m with a scale of 2 and a move by (10, 0, 0) is
// thus 10 m tall and stands at x = 10. In the other order, the move would
// double too, and it would stand at x = 20. The code calls X · S · R · T the
// placement Mᵢ of the instance i.
//
// Nesting. An instancer can place another instancer. Say a lamppost holds 2
// lamps, and a street holds 10 lampposts. Then there are 2 · 10 = 20 lamps.
// Devices take one level of instances, so umbra flattens the two into one list
// of 20. The transform of each is the lamp's place on its post, followed by the
// post's place in the street.
//
// Values with the same name. An instance's value replaces the prototype's
// primvar of that name. Among nested instancers, the innermost one's counts.
//
// Motion. Any of these transforms may change while the shutter is open. umbra
// multiplies them one motion sample at a time
// (include/umbra/render/frontend/delegate/motion.h).
//
// The types. A transform's type names the spaces that it joins. P goes from the
// object's space to the world. The others then move what is already in the
// world, so each goes from the world to the world
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).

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

// A transform within the world: an instancer's, an instance's, or a part of an
// instance's placement (see the end of the file's description).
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
// Several meshes that sync in parallel may share an instancer. Hydra syncs the
// instancer and its parents under a lock, before the first of them reads it.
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
