// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How instancers are synced and flattened. Instancing, the order of the
// placement parts and nesting are in
// include/umbra/render/frontend/delegate/instancer.h.
//
// 1. An instancer's sync samples each placement part over the shutter. The
//    parts are transforms, scales, rotations and translations. Each sample
//    is an array of one matrix per instance. Each rotation becomes a unit
//    quaternion first. If any part's count of instances changes among its
//    samples, the whole instancer is sampled at the frame alone.
// 2. The motion sample count is the largest that the instancer's transform
//    and its parts need. At each equally spaced time:
//    a. BlendTransformArrays reads each part between its two bracketing
//       samples.
//    b. The parts multiply in order into one transform per instance.
//    An instance whose samples are all equal keeps one.
// 3. The sync reads the per-instance primvars flattened, as one constant
//    value array each. It converts displayColor into ACEScg.
// 4. Placing a prim syncs its instancer and the instancer's parents. It
//    takes the instances of this level and flattens them through each
//    parent. Every instance of the level below goes under every instance
//    of the parent that places that level.
// 5. Each flat instance composes with the prim's own transform, motion
//    sample by motion sample. A still result collapses to one sample.

#include "umbra/render/frontend/delegate/instancer.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/matrix4f.h>
#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/enums.h>
#include <pxr/imaging/hd/instancer.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/path.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/plural.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/prim/instance.h"
#include "umbra/render/frontend/delegate/gf.h"
#include "umbra/render/frontend/delegate/motion.h"
#include "umbra/render/frontend/delegate/motion_samples.h"
#include "umbra/render/frontend/delegate/own_materials.h"
#include "umbra/render/frontend/delegate/primvar.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::delegate {
namespace {

// The elements of `value`, an array of one of Ts, each made a transform by
// `make`. A value of another type gives none, so its part applies nothing.
template <typename... Ts, typename Make>
std::vector<WorldToWorld> Matrices(const pxr::VtValue& value,
                                   const Make& make) {
  std::vector<WorldToWorld> matrices;
  const auto take = [&]<typename T> {
    if (!value.IsHolding<pxr::VtArray<T>>()) {
      return false;
    }
    for (const T& element : value.UncheckedGet<pxr::VtArray<T>>()) {
      matrices.push_back(make(element));
    }
    return true;
  };
  static_cast<void>((take.template operator()<Ts>() || ...));
  return matrices;
}

// The hydra:instance* primvars that place the instances. They apply in
// this order: transform, scale, rotation, then translation.
enum class Part : std::uint8_t {
  // hydra:instanceTransforms: a full 4 × 4 matrix per instance.
  kTransforms,
  // hydra:instanceScales: a scale per axis, unitless.
  kScales,
  // hydra:instanceRotations: a quaternion per instance.
  kRotations,
  // hydra:instanceTranslations: in the stage's units.
  kTranslations,
};
// Every part, in the order the parts apply. A part's position here is also
// its index.
constexpr std::array kParts = {
    Part::kTransforms,
    Part::kScales,
    Part::kRotations,
    Part::kTranslations,
};

// One part of each instance's placement, as a transform, by instance index.
using PartTransforms = std::vector<WorldToWorld>;
// The samples of each part, in the order of kParts.
using PartSamples = std::array<TimedSamples<PartTransforms>, kParts.size()>;

// The name of the primvar of `part`, as Hydra's instancer tokens give it.
const pxr::TfToken& NameOf(Part part) {
  switch (part) {
    case Part::kTransforms:
      return pxr::HdInstancerTokens->instanceTransforms;
    case Part::kScales:
      return pxr::HdInstancerTokens->instanceScales;
    case Part::kRotations:
      return pxr::HdInstancerTokens->instanceRotations;
    case Part::kTranslations:
      break;
  }
  return pxr::HdInstancerTokens->instanceTranslations;
}

// `value`, the instanceRotations of the instancer at `prim_id`, as the
// rotation matrix of each instance's quaternion. Each quaternion is made
// unit length first.
//
// A quaternion q = w + xi + yj + zk rotates a vector v as q v q⁻¹. That does
// not depend on |q|, so q and q/|q| are the same rotation. The matrix of q
// does depend on |q|. Its diagonal terms, such as 1 − 2(y² + z²), assume
// w² + x² + y² + z² = 1 to drop w². So the matrix is that rotation only for
// |q| = 1. Take q = s·u, with u a unit quaternion and s = |q|. The matrix's
// upper 3 × 3 is then
//
//   (1 − s²)·I + s²·R(u)
//
// This blend of the identity and the rotation R(u) scales and shears as well
// as rotates. USD asks for unit quaternions, but an authored one need not be
// unit length. A GfQuath's half-precision components rarely give exactly 1.
// Dividing q by |q| first keeps the rotation alone. A zero quaternion is no
// rotation at all. It is taken as the identity, and a warning counts such
// quaternions.
PartTransforms RotationsOf(const pxr::VtValue& value,
                           const pxr::SdfPath& prim_id) {
  std::size_t zeros = 0;
  PartTransforms rotations = Matrices<pxr::GfQuath, pxr::GfQuatf, pxr::GfQuatd>(
      value, [&](const auto& rotation) {
        // The length is 0 as Imath measures it: √(r² + (i² + j² + k²)) in
        // double. A quaternion of tiny components underflows to 0 too.
        const std::array<double, 4> parts = QuaternionComponents(rotation);
        const double squared_length =
            (parts.at(0) * parts.at(0)) +
            ((parts.at(1) * parts.at(1)) + (parts.at(2) * parts.at(2)) +
             (parts.at(3) * parts.at(3)));
        if (squared_length == 0.0) {
          ++zeros;
        }
        // RotationOf normalizes first. The zero quaternion gives the
        // identity.
        return RotationOf<base::math::World>(rotation).AsTransform();
      });
  if (zeros > 0) {
    UMBRA_LOG_WARNING(kUsd, "{}: {} zero instance {} taken as the identity",
                      prim_id.GetString(), base::diagnostic::FormatCount(zeros),
                      base::diagnostic::Plural(zeros, "rotation", "rotations"));
  }
  return rotations;
}

// `value`, the primvar of `part` of the instancer at `prim_id`, as a
// transform per instance:
// - a matrix as it is;
// - a scale or a translation as the matrix that applies it;
// - a quaternion as its rotation matrix (see RotationsOf).
// A value of another type gives none.
PartTransforms TransformsOf(Part part, const pxr::VtValue& value,
                            const pxr::SdfPath& prim_id) {
  switch (part) {
    case Part::kTransforms:
      return Matrices<pxr::GfMatrix4d, pxr::GfMatrix4f>(
          value, [](const auto& matrix) {
            return TransformOf<base::math::World, base::math::World>(matrix);
          });
    case Part::kScales:
      return Matrices<pxr::GfVec3f, pxr::GfVec3d, pxr::GfVec3h>(
          value,
          [](const auto& scale) { return ScaleOf<base::math::World>(scale); });
    case Part::kRotations:
      return RotationsOf(value, prim_id);
    case Part::kTranslations:
      break;
  }
  return Matrices<pxr::GfVec3f, pxr::GfVec3d, pxr::GfVec3h>(
      value, [](const auto& translation) {
        return TranslationOf<base::math::World>(translation);
      });
}

// The samples of `part` of the instancer at `prim_id` over `shutter`. The
// part's value at the frame stands alone when the shutter spans no interval,
// or Hydra gives no samples.
TimedSamples<PartTransforms> SamplePart(pxr::HdSceneDelegate& delegate,
                                        const pxr::SdfPath& prim_id, Part part,
                                        const scene::Shutter& shutter) {
  TimedSamples<pxr::VtValue> values;
  if (IsMotionBlurred(shutter)) {
    values = SamplePrimvar(delegate, prim_id, NameOf(part), shutter);
  }
  if (values.values.empty()) {
    values = {
        .times = {base::quantity::FrameOffset()},
        .values = {delegate.Get(prim_id, NameOf(part))},
    };
  }
  TimedSamples<PartTransforms> samples{
      .times = std::move(values.times),
      .values = {},
  };
  samples.values.reserve(values.values.size());
  for (const pxr::VtValue& value : values.values) {
    samples.values.push_back(TransformsOf(part, value, prim_id));
  }
  return samples;
}

// The samples of every part of the instancer at `prim_id` over `shutter`,
// in the order of kParts.
PartSamples SampleParts(pxr::HdSceneDelegate& delegate,
                        const pxr::SdfPath& prim_id,
                        const scene::Shutter& shutter) {
  PartSamples samples;
  for (const Part part : kParts) {
    samples.at(static_cast<std::size_t>(part)) =
        SamplePart(delegate, prim_id, part, shutter);
  }
  return samples;
}

// Whether the number of instances some part places changes among its
// samples. Instances that appear or vanish cannot be blended.
bool HasChangingCount(const PartSamples& samples) {
  return std::ranges::any_of(
      samples, [](const auto& part) { return !HasSameSizes(part.values); });
}

// The transform of each instance, from the parts of its placement at one
// time. A part too short for an instance gives that instance the identity.
PartTransforms InstanceTransforms(
    const std::array<PartTransforms, kParts.size()>& parts) {
  std::size_t count = 0;
  for (const PartTransforms& part : parts) {
    count = std::max(count, part.size());
  }
  // For row vectors, multiplying on the right applies each part after the
  // ones before it: X, then S, R and T.
  PartTransforms transforms(count, WorldToWorld());
  for (const PartTransforms& part : parts) {
    for (std::size_t i = 0; i < part.size(); ++i) {
      transforms.at(i) = transforms.at(i) * part.at(i);
    }
  }
  return transforms;
}

// The transform of each instance at `time`. Each part blends between its
// bracketing samples, and then the parts compose. Each part blends on its
// own, rather than the composed transform, so that a rotation part turns
// along its arc.
PartTransforms InstanceTransformsAt(const PartSamples& samples,
                                    base::quantity::FrameOffset time) {
  std::array<PartTransforms, kParts.size()> parts;
  for (std::size_t part = 0; part < kParts.size(); ++part) {
    parts.at(part) =
        ValueAt(samples.at(part), time,
                BlendTransformArrays<base::math::World, base::math::World>);
  }
  return InstanceTransforms(parts);
}

// The motion samples of each instance's transform: `count` equally spaced
// over `shutter`. An instance that does not move keeps one. Every instance
// that moves gets the same count.
std::vector<TransformMotion<base::math::World, base::math::World>>
InstanceMotion(const PartSamples& samples, const scene::Shutter& shutter,
               MotionSamples count) {
  std::vector<TransformMotion<base::math::World, base::math::World>> motion;
  for (MotionSampleIndex index; index < MotionSampleIndex() + count; ++index) {
    const PartTransforms transforms =
        InstanceTransformsAt(samples, UniformTime(shutter, index, count));
    motion.resize(std::max(motion.size(), transforms.size()));
    for (std::size_t instance = 0; instance < transforms.size(); ++instance) {
      motion.at(instance).push_back(transforms.at(instance));
    }
  }
  for (TransformMotion<base::math::World, base::math::World>& instance :
       motion) {
    CollapseStill(instance);
  }
  return motion;
}

// Whether `name` is one of the hydra:instance* primvars. Those place the
// instances rather than shade them.
bool IsPlacement(const pxr::TfToken& name) {
  return name == pxr::HdInstancerTokens->instanceTransforms ||
         name == pxr::HdInstancerTokens->instanceScales ||
         name == pxr::HdInstancerTokens->instanceRotations ||
         name == pxr::HdInstancerTokens->instanceTranslations;
}

// The numeric primvars the instancer at `prim_id` gives per instance, with
// displayColor in ACEScg. Other primvars are dropped with a debug message.
// Each primvar holds every instance's value in one constant array. ValueAt
// cuts that array per instance.
std::vector<scene::Primvar> InstancePrimvars(pxr::HdSceneDelegate& delegate,
                                             const pxr::SdfPath& prim_id) {
  static constexpr std::array kInterpolations = {
      pxr::HdInterpolationInstance,
  };
  std::vector<scene::Primvar> primvars;
  for (const SourcePrimvar& source : ReadPrimvars(
           delegate, prim_id, kInterpolations, PrimvarIndices::kFlattened)) {
    if (IsPlacement(source.name)) {
      continue;
    }
    if (auto primvar = ConstantPrimvar(source, prim_id.GetString());
        primvar.has_value()) {
      primvars.push_back(std::move(*primvar));
    }
  }
  ConvertDisplayColor(delegate, prim_id, primvars);
  return primvars;
}

// The value at `index` of `primvar`, as a primvar of one value: the
// `components` numbers at that index. `index` is below primvar.Count().
scene::Primvar ValueAt(const scene::Primvar& primvar, std::size_t index) {
  scene::Primvar element{
      .name = primvar.name,
      .rate = scene::PrimvarRate::kConstant,
      .components = primvar.components,
      .values = {},
      .indices = {},
  };
  std::visit(
      [&](const auto& numbers) {
        const auto first = std::span(numbers).subspan(
            index * primvar.components.Value(), primvar.components.Value());
        element.values.template emplace<std::remove_cvref_t<decltype(numbers)>>(
            first.begin(), first.end());
      },
      primvar.values);
  return element;
}

// Whether `primvars` holds a primvar named `name`. An inner instancer's
// primvar hides an outer one's of that name.
bool HasPrimvar(const std::vector<scene::Primvar>& primvars,
                const std::string& name) {
  return std::ranges::any_of(primvars, [&](const scene::Primvar& primvar) {
    return primvar.name == name;
  });
}

// `inner` placed by `outer`. The transforms compose as inner × outer, sample
// by sample. The result adds the primvars of `outer` that `inner` does not
// give.
FlatInstance<base::math::World> Compose(
    const FlatInstance<base::math::World>& inner,
    const FlatInstance<base::math::World>& outer) {
  FlatInstance<base::math::World> composed{
      .transforms = ComposeMotion(inner.transforms, outer.transforms),
      .primvars = inner.primvars,
  };
  for (const scene::Primvar& primvar : outer.primvars) {
    if (!HasPrimvar(composed.primvars, primvar.name)) {
      composed.primvars.push_back(primvar);
    }
  }
  return composed;
}

// Every instance of `inner` placed by each of `outer`: |outer| × |inner|
// instances, with `outer` as the outer loop.
std::vector<FlatInstance<base::math::World>> Flatten(
    const std::vector<FlatInstance<base::math::World>>& inner,
    const std::vector<FlatInstance<base::math::World>>& outer) {
  std::vector<FlatInstance<base::math::World>> flattened;
  flattened.reserve(outer.size() * inner.size());
  for (const FlatInstance<base::math::World>& placement : outer) {
    for (const FlatInstance<base::math::World>& instance : inner) {
      flattened.push_back(Compose(instance, placement));
    }
  }
  return flattened;
}

}  // namespace

InstancerPrim::InstancerPrim(pxr::HdSceneDelegate* delegate,
                             const pxr::SdfPath& prim_id, SyncCounter& counter,
                             const scene::Shutter& shutter)
    : pxr::HdInstancer(delegate, prim_id),
      counter_(&counter),
      shutter_(&shutter) {}

void InstancerPrim::Sync(pxr::HdSceneDelegate* delegate,
                         pxr::HdRenderParam* UMBRA_NULLABLE /*render_param*/,
                         pxr::HdDirtyBits* dirty_bits) {
  const SyncTimer timer(counter_, contract::metric::PrimType::kInstancer);
  _UpdateInstancer(delegate, dirty_bits);
  visibility_ = delegate->GetVisible(GetId()) ? Visibility::kVisible
                                              : Visibility::kInvisible;
  SampleMotion(*delegate);
  primvars_ = InstancePrimvars(*delegate, GetId());
  if (synced_ == Synced::kNotSynced) {
    synced_ = Synced::kSynced;
    counter_->Add(1);
    const contract::prim::InstanceCount instances = CountInstances();
    UMBRA_LOG_TRACE(kUsd, "synced {} ({} instance{})", GetId().GetString(),
                    base::diagnostic::FormatCount(instances.Value()),
                    instances == contract::prim::InstanceCount(1) ? "" : "s");
  }
}

void InstancerPrim::SampleMotion(pxr::HdSceneDelegate& delegate) {
  // A local copy, closed below when instances appear or vanish.
  scene::Shutter shutter = *shutter_;
  motion_outcome_ = MotionOutcome::kSampled;
  PartSamples parts = SampleParts(delegate, GetId(), shutter);
  // Instances that appear or vanish within the shutter have no blur. Neither
  // do the instancer's other instances.
  if (HasChangingCount(parts)) {
    motion_outcome_ = MotionOutcome::kTopologyChanges;
    shutter = {};
    parts = SampleParts(delegate, GetId(), shutter);
  }
  const WorldToWorld frame = TransformOf<base::math::World, base::math::World>(
      delegate.GetInstancerTransform(GetId()));
  const TimedSamples<WorldToWorld> transform =
      SampleTransform(delegate, GetId(), frame, shutter);
  // One count serves the instancer's transform and all its parts. The
  // instances' samples then line up with each other and with I.
  MotionSampleCount count = CountMotionSamples(transform.times, shutter);
  for (const auto& part : parts) {
    count = Merge(count, CountMotionSamples(part.times, shutter));
  }
  transform_ = ResampleTransform(transform, frame, shutter).motion;
  instance_transforms_ = InstanceMotion(parts, shutter, count.count);
  const bool moves =
      transform_.size() > 1 ||
      std::ranges::any_of(instance_transforms_, [](const auto& instance) {
        return instance.size() > 1;
      });
  // Resampling down matters only for an instancer that moves.
  if (motion_outcome_ == MotionOutcome::kSampled && moves) {
    motion_outcome_ = count.outcome;
  }
}

contract::prim::InstanceCount InstancerPrim::CountInstances() const {
  contract::prim::InstanceCount count;
  for (const pxr::SdfPath& prototype :
       GetDelegate()->GetInstancerPrototypes(GetId())) {
    count += contract::prim::InstanceCount(
        GetDelegate()->GetInstanceIndices(GetId(), prototype).size());
  }
  return count;
}

FlatInstance<base::math::World> InstancerPrim::Instance(
    contract::prim::InstanceIndex index) const {
  const std::size_t position = index.Position();
  FlatInstance<base::math::World> instance;
  instance.transforms =
      position < instance_transforms_.size()
          ? ComposeMotion(instance_transforms_.at(position), transform_)
          : transform_;
  for (const scene::Primvar& primvar : primvars_) {
    if (position < primvar.Count()) {
      instance.primvars.push_back(ValueAt(primvar, position));
    }
  }
  return instance;
}

std::vector<FlatInstance<base::math::World>> InstancerPrim::OwnInstances(
    const pxr::SdfPath& prototype) const {
  std::vector<FlatInstance<base::math::World>> instances;
  if (visibility_ == Visibility::kInvisible) {
    return instances;
  }
  const pxr::VtIntArray indices =
      GetDelegate()->GetInstanceIndices(GetId(), prototype);
  instances.reserve(indices.size());
  for (const int index : indices) {
    // A negative index names no instance.
    if (index >= 0) {
      instances.push_back(Instance(
          contract::prim::InstanceIndex(static_cast<std::uint64_t>(index))));
    }
  }
  return instances;
}

const InstancerPrim* UMBRA_NULLABLE InstancerPrim::Parent() const {
  if (GetParentId().IsEmpty()) {
    return nullptr;
  }
  return dynamic_cast<const InstancerPrim*>(
      GetDelegate()->GetRenderIndex().GetInstancer(GetParentId()));
}

std::vector<FlatInstance<base::math::World>> InstancerPrim::Instances(
    const pxr::SdfPath& prototype) const {
  std::vector<FlatInstance<base::math::World>> instances =
      OwnInstances(prototype);
  // Each parent places every instance of the level below once for each of
  // the parent's own instances of that level's instancer.
  const InstancerPrim* level = this;
  for (const InstancerPrim* parent = Parent();
       parent != nullptr && !instances.empty();
       level = parent, parent = parent->Parent()) {
    const std::vector<FlatInstance<base::math::World>> outer =
        parent->OwnInstances(level->GetId());
    instances = Flatten(instances, outer);
  }
  return instances;
}

namespace {

// The instances of the prim at `prim_id` that the instancer at
// `instancer_id` places, within the world. It syncs the instancer and its
// parents first. An empty `instancer_id` gives one instance, the identity.
std::vector<FlatInstance<base::math::World>> InstancesPlacing(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const pxr::SdfPath& instancer_id) {
  std::vector<FlatInstance<base::math::World>> instances;
  if (instancer_id.IsEmpty()) {
    instances.emplace_back();
    return instances;
  }
  pxr::HdRenderIndex& index = delegate.GetRenderIndex();
  pxr::HdInstancer::_SyncInstancerAndParents(index, instancer_id);
  // Every instancer is umbra's, since the render delegate creates no other.
  if (const auto* const instancer =
          dynamic_cast<const InstancerPrim*>(index.GetInstancer(instancer_id));
      instancer != nullptr) {
    instances = instancer->Instances(prim_id);
  }
  return instances;
}

}  // namespace

template <typename Space>
Placement<Space> PlaceInstances(pxr::HdSceneDelegate& delegate,
                                const pxr::SdfPath& prim_id,
                                const pxr::SdfPath& instancer_id,
                                const scene::Shutter& shutter) {
  const SampledTransform<Space, base::math::World> prim_to_world =
      SampleTransformMotion<Space>(delegate, prim_id, shutter);
  Placement<Space> placement{
      .instances = {},
      .outcome = prim_to_world.outcome,
  };
  std::vector<FlatInstance<base::math::World>> instances =
      InstancesPlacing(delegate, prim_id, instancer_id);
  // P, the prim's own transform, applies first: P × the instance's
  // transform.
  placement.instances.reserve(instances.size());
  for (FlatInstance<base::math::World>& instance : instances) {
    FlatInstance<Space>& placed =
        placement.instances.emplace_back(FlatInstance<Space>{
            .transforms =
                ComposeMotion(prim_to_world.motion, instance.transforms),
            .primvars = std::move(instance.primvars),
        });
    CollapseStill(placed.transforms);
  }
  return placement;
}

template Placement<base::math::Object> PlaceInstances<base::math::Object>(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const pxr::SdfPath& instancer_id, const scene::Shutter& shutter);
template Placement<base::math::Light> PlaceInstances<base::math::Light>(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const pxr::SdfPath& instancer_id, const scene::Shutter& shutter);

}  // namespace umbra::render::frontend::delegate
