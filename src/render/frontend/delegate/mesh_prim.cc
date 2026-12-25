// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a mesh prim syncs. include/umbra/render/frontend/delegate/mesh_prim.h
// says what the host copy holds after each sync, and
// include/umbra/render/frontend/delegate/mesh.h explains the conversion.
//
// 1. Sync reads whether the mesh is visible, its instancer and its material. A
//    mesh that is not placed yet is then converted whole. Any other is updated
//    from its dirty bits.
// 2. A whole conversion starts by reading the mesh: its faces, its subdivision
//    tags, its primvars, and its points at the frame and over the shutter. When
//    the number of points changes while the shutter is open, no point can be
//    blended with its next place. The mesh then has no blur, and neither have
//    its instances.
// 3. A mesh of polygons is converted, and then placed. A smooth surface is
//    placed first, because its triangles are sized for the instance that looks
//    largest. Then it is refined. The refinement is timed into the counter,
//    with the number of triangles before and after, and logged at trace level.
// 4. The sync reads the displayColor, the light of a mesh that glows, and the
//    materials of parts of the mesh. Each triangle takes the material of its
//    source face.
// 5. An update turns dirty bits into change flags:
//    a. When only the points changed, and not their number, it converts the
//       points alone.
//    b. For any other change of the geometry, it converts all of it again.
//    c. A smooth surface is refined again when the change alters the surface or
//       the instance that looks largest.
// 6. The arrays that the change flags do not name are freed. The host copy then
//    holds only what the commit hands over.

#include "umbra/render/frontend/delegate/mesh_prim.h"

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/dataSourceLocator.h>
#include <pxr/imaging/hd/dirtyBitsTranslator.h>
#include <pxr/imaging/hd/enums.h>
#include <pxr/imaging/hd/extComputationUtils.h>
#include <pxr/imaging/hd/geomSubset.h>
#include <pxr/imaging/hd/lightSchema.h>
#include <pxr/imaging/hd/mesh.h>
#include <pxr/imaging/hd/meshTopology.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/path.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "subdivided_mesh.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/prototype.h"
#include "umbra/render/frontend/delegate/gf.h"
#include "umbra/render/frontend/delegate/instancer.h"
#include "umbra/render/frontend/delegate/light.h"
#include "umbra/render/frontend/delegate/mesh.h"
#include "umbra/render/frontend/delegate/meters.h"
#include "umbra/render/frontend/delegate/motion.h"
#include "umbra/render/frontend/delegate/motion_samples.h"
#include "umbra/render/frontend/delegate/own_materials.h"
#include "umbra/render/frontend/delegate/primvar.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/scene/host_copy.h"
#include "umbra/render/frontend/subdivision/dicing.h"
#include "umbra/render/frontend/subdivision/subdivision.h"

namespace umbra::render::frontend::delegate {
namespace {

// The points of `points`, one motion sample of a converted mesh. Devices
// index a mesh's points in 32 bits, so a mesh holds no more.
contract::prim::PointCount PointsIn(std::span<const scene::Float3> points) {
  UMBRA_ASSERT(points.size() <= std::numeric_limits<std::uint32_t>::max(),
               "a mesh's points are indexed in 32 bits");
  return contract::prim::PointCount(static_cast<std::uint32_t>(points.size()));
}

// Gives `bits` kDirtyEmission when `locators` hold a mesh's light data
// source. MeshLightAPI authors that data source.
void EmissionBitsOf(const pxr::HdDataSourceLocatorSet& locators,
                    pxr::HdDirtyBits* const bits) {
  if (locators.Intersects(pxr::HdLightSchema::GetDefaultLocator())) {
    *bits |= kDirtyEmission;
  }
}

// Gives `locators` a mesh's light data source when `bits` hold
// kDirtyEmission.
void EmissionLocatorsOf(pxr::HdDirtyBits bits,
                        pxr::HdDataSourceLocatorSet* const locators) {
  if ((bits & kDirtyEmission) != 0U) {
    locators->append(pxr::HdLightSchema::GetDefaultLocator());
  }
}

// The interpolations of the primvars a mesh takes: all of UsdGeom's except
// instance, which belongs to an instancer.
constexpr std::array kMeshInterpolations = {
    pxr::HdInterpolationConstant,    pxr::HdInterpolationUniform,
    pxr::HdInterpolationVarying,     pxr::HdInterpolationVertex,
    pxr::HdInterpolationFaceVarying,
};

// The ext computation primvar that gives the points of the mesh at
// `prim_id`, as usdSkelImaging gives those of a skinned mesh. Empty when the
// points are a plain primvar.
std::optional<pxr::HdExtComputationPrimvarDescriptor> ComputedPointsOf(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id) {
  for (pxr::HdExtComputationPrimvarDescriptor& descriptor :
       delegate.GetExtComputationPrimvarDescriptors(
           prim_id, pxr::HdInterpolationVertex)) {
    if (descriptor.name == pxr::HdTokens->points) {
      return std::move(descriptor);
    }
  }
  return std::nullopt;
}

// The points of the mesh at `prim_id` at the frame. Computed points are the
// output of `computed`.
pxr::VtValue PointsAtFrame(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const std::optional<pxr::HdExtComputationPrimvarDescriptor>& computed) {
  if (!computed.has_value()) {
    return delegate.Get(prim_id, pxr::HdTokens->points);
  }
  pxr::HdExtComputationUtils::ValueStore values =
      pxr::HdExtComputationUtils::GetComputedPrimvarValues({*computed},
                                                           &delegate);
  const auto found = values.find(pxr::HdTokens->points);
  return found != values.end() ? std::move(found->second) : pxr::VtValue();
}

// The samples of the output of `computed` over `shutter`, which spans an
// interval. There is one at each time the inputs are sampled at, and the
// skinning runs at each.
TimedSamples<pxr::VtValue> SampleComputedPoints(
    pxr::HdSceneDelegate& delegate,
    const pxr::HdExtComputationPrimvarDescriptor& computed,
    const scene::Shutter& shutter) {
  using Utils = pxr::HdExtComputationUtils;
  Utils::SampledValueStore<kMaxMotionSamples.Value()> values;
  // Every time is computed, and none is dropped. More than kMaxMotionSamples
  // samples are resampled down, as a plain primvar's are.
  Utils::SampleComputedPrimvarValues<kMaxMotionSamples.Value()>(
      {computed}, &delegate, HydraTimeOf(shutter.open),
      HydraTimeOf(shutter.close), std::numeric_limits<std::size_t>::max(),
      &values);
  const auto found = values.find(pxr::HdTokens->points);
  if (found == values.end()) {
    return {};
  }
  return FromArray(found->second);
}

// `points`, which Hydra gives in the mesh's object space, as umbra's points.
// They stay in float, and in the stage's units.
std::vector<base::math::Pointf<base::math::Object>> PointsOf(
    const pxr::VtVec3fArray& points) {
  std::vector<base::math::Pointf<base::math::Object>> converted;
  converted.reserve(points.size());
  for (const pxr::GfVec3f& point : points) {
    converted.push_back(PointOf<base::math::Object, float>(point));
  }
  return converted;
}

// The motion samples over `shutter` of the points of the mesh at `prim_id`.
// `frame` holds the points at the frame. When the count changes within the
// shutter, there are none (kTopologyChanges). Points cannot then be blended
// one for one. Computed points are sampled from the output of `computed`.
// Samples are blended linearly between Hydra's samples.
Motion<std::vector<base::math::Pointf<base::math::Object>>> SamplePoints(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    const std::optional<pxr::HdExtComputationPrimvarDescriptor>& computed,
    const pxr::VtValue& frame, const scene::Shutter& shutter) {
  if (!IsMotionBlurred(shutter) || !frame.IsHolding<pxr::VtVec3fArray>()) {
    return {};
  }
  const TimedSamples<pxr::VtValue> sampled =
      computed.has_value()
          ? SampleComputedPoints(delegate, *computed, shutter)
          : SamplePrimvar(delegate, prim_id, pxr::HdTokens->points, shutter);
  const std::size_t count = frame.UncheckedGet<pxr::VtVec3fArray>().size();
  TimedSamples<std::vector<base::math::Pointf<base::math::Object>>> samples{
      .times = sampled.times,
      .values = {},
  };
  for (const pxr::VtValue& value : sampled.values) {
    if (!value.IsHolding<pxr::VtVec3fArray>() ||
        value.UncheckedGet<pxr::VtVec3fArray>().size() != count) {
      return {.samples = {}, .outcome = MotionOutcome::kTopologyChanges};
    }
    samples.values.push_back(PointsOf(value.UncheckedGet<pxr::VtVec3fArray>()));
  }
  return MotionOf(samples, shutter, BlendPoints);
}

// The GeomSubsets of `topology` bound to a material: face sets with a
// material id. Their negative face indices are dropped.
std::vector<MaterialSubset> MaterialSubsets(
    const pxr::HdMeshTopology& topology) {
  std::vector<MaterialSubset> subsets;
  for (const pxr::HdGeomSubset& subset : topology.GetGeomSubsets()) {
    if (subset.type != pxr::HdGeomSubset::TypeFaceSet ||
        subset.materialId.IsEmpty()) {
      continue;
    }
    MaterialSubset bound{.material = subset.materialId, .faces = {}};
    for (const int face : subset.indices | std::views::filter([](int face) {
                            return face >= 0;
                          })) {
      bound.faces.push_back(static_cast<std::uint32_t>(face));
    }
    subsets.push_back(std::move(bound));
  }
  return subsets;
}

}  // namespace

void MapEmissionToDirtyBit() {
  static std::once_flag once;
  std::call_once(once, [] {
    pxr::HdDirtyBitsTranslator::RegisterTranslatorsForCustomRprimType(
        pxr::HdPrimTypeTokens->mesh, EmissionBitsOf, EmissionLocatorsOf);
  });
}

MeshPrim::MeshPrim(const pxr::SdfPath& prim_id, SyncCounter& counter,
                   MetersPerUnit meters_per_unit, const scene::Shutter& shutter,
                   const subdivision::DicingView& dicing)
    : pxr::HdMesh(prim_id),
      counter_(&counter),
      meters_per_unit_(meters_per_unit),
      shutter_(&shutter),
      dicing_(&dicing) {}

pxr::HdDirtyBits MeshPrim::GetInitialDirtyBitsMask() const {
  return pxr::HdChangeTracker::AllSceneDirtyBits | kDirtyEmission;
}

void MeshPrim::Sync(pxr::HdSceneDelegate* delegate,
                    pxr::HdRenderParam* UMBRA_NULLABLE /*render_param*/,
                    pxr::HdDirtyBits* dirty_bits,
                    const pxr::TfToken& /*repr*/) {
  const SyncTimer timer(counter_, contract::metric::PrimType::kMesh);
  const pxr::HdDirtyBits bits = *dirty_bits;
  delegate_ = delegate;
  _UpdateVisibility(delegate, dirty_bits);
  _UpdateInstancer(delegate, dirty_bits);
  if ((bits & pxr::HdChangeTracker::DirtyMaterialId) != 0U) {
    SetMaterialId(delegate->GetMaterialId(GetId()));
  }
  const bool placed = state_ == MeshState::kConverted &&
                      instance_count_ > contract::prim::InstanceCount();
  if (!IsVisible()) {
    state_ = MeshState::kInvisible;
    instance_count_ = contract::prim::InstanceCount();
  } else if (placed) {
    Update(*delegate, bits);
  } else {
    Convert(*delegate);
  }
  *dirty_bits &= ~(pxr::HdChangeTracker::AllSceneDirtyBits | kDirtyEmission);
  counter_->Add();
  LogSync();
}

void MeshPrim::LogSync() const {
  if (state_ != MeshState::kConverted || changes_ != scene::kWholeMesh) {
    UMBRA_LOG_TRACE(kUsd, "synced {}", GetId().GetString());
    return;
  }
  const std::size_t triangles = mesh_.triangles.size();
  UMBRA_LOG_TRACE(
      kUsd, "synced {} ({} triangle{}, {} instance{})", GetId().GetString(),
      base::diagnostic::FormatCount(triangles), triangles == 1 ? "" : "s",
      base::diagnostic::FormatCount(instance_count_.Value()),
      instance_count_ == contract::prim::InstanceCount(1) ? "" : "s");
}

void MeshPrim::LogDiced(const ConvertedMesh& diced,
                        std::chrono::steady_clock::duration time) const {
  const subdivision::RefineStatistics& refine = diced.refine;
  const std::size_t triangles = diced.mesh.triangles.size();
  UMBRA_LOG_TRACE(
      kUsd,
      "diced {}: {} face{}, rates {}–{}, {} round{}, {} triangle{}, the "
      "longest edge {:.3g} pixels for a dicing rate of {}, {}",
      GetId().GetString(), base::diagnostic::FormatCount(refine.faces.Value()),
      refine.faces == contract::prim::FaceCount(1) ? "" : "s",
      refine.min_edge_rate, refine.max_edge_rate, refine.rounds,
      refine.rounds == subdivision::RoundCount(1) ? "" : "s",
      base::diagnostic::FormatCount(triangles), triangles == 1 ? "" : "s",
      diced.longest_edge.Value(), dicing_->rate.Value(),
      base::diagnostic::FormatDuration(time));
}

void MeshPrim::Convert(pxr::HdSceneDelegate& delegate) {
  ConvertGeometry(delegate);
  if (state_ != MeshState::kConverted) {
    return;
  }
  // A subdivided mesh is placed before it is refined.
  if (subdivision_scheme_.empty()) {
    Place(delegate);
  }
  changes_ = scene::kWholeMesh;
}

namespace {

// The dirty bits of a mesh's placement: what changes the instances'
// transforms or count.
constexpr pxr::HdDirtyBits kPlacementBits =
    pxr::HdChangeTracker::DirtyTransform |
    pxr::HdChangeTracker::DirtyInstancer |
    pxr::HdChangeTracker::DirtyInstanceIndex;

// The dirty bits that have a subdivided mesh refined again. They are
// anything that changes its limit surface, its primvars on it, or the
// instance that looks largest. Another such instance changes the dicing.
constexpr pxr::HdDirtyBits kRefineBits =
    kPlacementBits | pxr::HdChangeTracker::DirtyTopology |
    pxr::HdChangeTracker::DirtySubdivTags | pxr::HdChangeTracker::DirtyPoints |
    pxr::HdChangeTracker::DirtyPrimvar | pxr::HdChangeTracker::DirtyDoubleSided;

}  // namespace

void MeshPrim::Refine(pxr::HdSceneDelegate& delegate, pxr::HdDirtyBits bits) {
  using contract::prim::ChangeFlags;
  const MotionOutcome outcome = points_outcome_;
  ConvertGeometry(delegate);
  if (state_ != MeshState::kConverted) {
    return;
  }
  // New triangles mean new topology, primvars and triangle materials.
  ChangeFlags flags =
      ChangeFlags::kTopology | ChangeFlags::kPrimvars | ChangeFlags::kMaterials;
  if ((bits & kPlacementBits) != 0U || points_outcome_ != outcome) {
    flags = flags | ChangeFlags::kPlacement;
  }
  if ((bits & kDirtyEmission) != 0U) {
    flags = flags | ChangeFlags::kEmission;
  }
  changes_ = changes_ | flags;
  KeepChanged();
}

void MeshPrim::RefineForView() {
  if (delegate_ == nullptr || !IsRefined() ||
      instance_count_ == contract::prim::InstanceCount()) {
    return;
  }
  // Hydra syncs the mesh after the tasks, and that sync refines it.
  const pxr::HdDirtyBits dirty =
      delegate_->GetRenderIndex().GetChangeTracker().GetRprimDirtyBits(GetId());
  if ((dirty & (kRefineBits | pxr::HdChangeTracker::DirtyVisibility)) != 0U) {
    return;
  }
  Refine(*delegate_, pxr::HdChangeTracker::Clean);
}

void MeshPrim::Update(pxr::HdSceneDelegate& delegate, pxr::HdDirtyBits bits) {
  if (!subdivision_scheme_.empty() && (bits & kRefineBits) != 0U) {
    Refine(delegate, bits);
    return;
  }
  const MotionOutcome outcome = points_outcome_;
  const std::optional<contract::prim::ChangeFlags> geometry =
      UpdateGeometry(delegate, bits);
  if (!geometry.has_value()) {
    return;
  }
  contract::prim::ChangeFlags flags = *geometry;
  // Points whose topology changes within the shutter leave the instances
  // without blur. Points that stop changing give the blur back.
  if ((bits & kPlacementBits) != 0U || points_outcome_ != outcome) {
    Place(delegate);
    flags = flags | contract::prim::ChangeFlags::kPlacement;
  }
  if ((bits & kDirtyEmission) != 0U) {
    ReadEmission(delegate);
    flags = flags | contract::prim::ChangeFlags::kEmission;
  }
  changes_ = changes_ | flags;
  KeepChanged();
}

contract::prim::ChangeFlags MeshPrim::DirtiedOf(pxr::HdDirtyBits bits) const {
  using Tracker = pxr::HdChangeTracker;
  using contract::prim::ChangeFlags;
  ChangeFlags flags = ChangeFlags::kNone;
  // Sidedness is a member of the topology on devices.
  if ((bits & (Tracker::DirtyTopology | Tracker::DirtyDoubleSided)) != 0U) {
    flags = flags | ChangeFlags::kTopology;
  }
  if ((bits & Tracker::DirtyPoints) != 0U) {
    flags = flags | ChangeFlags::kPoints;
    // Computed normals follow the points.
    if (normals_ == NormalsSource::kComputed) {
      flags = flags | ChangeFlags::kPrimvars;
    }
  }
  if ((bits & (Tracker::DirtyPrimvar | Tracker::DirtyNormals)) != 0U) {
    flags = flags | ChangeFlags::kPrimvars;
  }
  if ((bits & Tracker::DirtyMaterialId) != 0U) {
    flags = flags | ChangeFlags::kMaterials;
  }
  return flags;
}

std::optional<contract::prim::ChangeFlags> MeshPrim::UpdateGeometry(
    pxr::HdSceneDelegate& delegate, pxr::HdDirtyBits bits) {
  using contract::prim::ChangeFlags;
  using contract::prim::HasAny;
  const ChangeFlags dirtied = DirtiedOf(bits);
  // The materials of the triangles of subsets need the triangles.
  const bool whole =
      HasAny(dirtied, ChangeFlags::kTopology | ChangeFlags::kPrimvars) ||
      (HasAny(dirtied, ChangeFlags::kMaterials) && !material_subsets_.empty());
  if (whole) {
    return ReconvertGeometry(delegate, dirtied);
  }
  const ChangeFlags materials = HasAny(dirtied, ChangeFlags::kMaterials)
                                    ? ChangeFlags::kMaterials
                                    : ChangeFlags::kNone;
  if (!HasAny(dirtied, ChangeFlags::kPoints)) {
    return materials;
  }
  if (ConvertPointsAlone(delegate) == PointsConversion::kConverted) {
    return materials | ChangeFlags::kPoints;
  }
  // The points changed count or motion. Everything that indexes them changes
  // too.
  return ReconvertGeometry(delegate, dirtied | ChangeFlags::kTopology);
}

std::optional<contract::prim::ChangeFlags> MeshPrim::ReconvertGeometry(
    pxr::HdSceneDelegate& delegate, contract::prim::ChangeFlags dirtied) {
  using contract::prim::ChangeFlags;
  const contract::prim::PointCount point_count = point_count_;
  const DisplayColor display_color = display_color_;
  ConvertGeometry(delegate);
  if (state_ != MeshState::kConverted) {
    return std::nullopt;
  }
  // A different count of points invalidates every index into them.
  if (contract::prim::HasAny(dirtied, ChangeFlags::kTopology) ||
      point_count_ != point_count) {
    return ChangeFlags::kTopology | ChangeFlags::kPrimvars |
           ChangeFlags::kMaterials;
  }
  // A mesh with no material of its own gets the display color material
  // when it has a displayColor, and the fallback one otherwise.
  if (display_color_ != display_color) {
    return dirtied | ChangeFlags::kMaterials;
  }
  return dirtied;
}

SourceMesh MeshPrim::ReadSource(pxr::HdSceneDelegate& delegate) {
  const std::optional<pxr::HdExtComputationPrimvarDescriptor> computed =
      ComputedPointsOf(delegate, GetId());
  SourceMesh source{
      .path = GetId().GetString(),
      .topology = GetMeshTopology(&delegate),
      .subdiv_tags = GetSubdivTags(&delegate),
      .points = PointsAtFrame(delegate, GetId(), computed),
      .point_motion = {},
      .primvars = ReadPrimvars(delegate, GetId(), kMeshInterpolations,
                               PrimvarIndices::kKept),
      .sidedness = IsDoubleSided(&delegate) ? scene::Sidedness::kDoubleSided
                                            : scene::Sidedness::kSingleSided,
  };
  Motion<std::vector<base::math::Pointf<base::math::Object>>> motion =
      SamplePoints(delegate, GetId(), computed, source.points, *shutter_);
  source.point_motion = std::move(motion.samples);
  points_outcome_ = motion.outcome;
  return source;
}

void MeshPrim::ReadDisplayColor(pxr::HdSceneDelegate& delegate) {
  ConvertDisplayColor(delegate, GetId(), mesh_.primvars);
  display_color_ = std::ranges::any_of(mesh_.primvars,
                                       [](const scene::Primvar& primvar) {
                                         return primvar.name == kDisplayColor;
                                       })
                       ? DisplayColor::kPresent
                       : DisplayColor::kAbsent;
}

void MeshPrim::ConvertGeometry(pxr::HdSceneDelegate& delegate) {
  const SourceMesh source = ReadSource(delegate);
  subdivision_scheme_ = IsSubdivided(source.topology)
                            ? source.topology.GetScheme().GetString()
                            : std::string();
  // Dicing measures a subdivided mesh on the instance that looks largest.
  // So the mesh is placed before it is refined.
  if (!subdivision_scheme_.empty()) {
    Place(delegate);
  }
  auto converted = subdivision_scheme_.empty()
                       ? ConvertMesh(source, meters_per_unit_)
                       : Dice(source);
  if (!converted.has_value()) {
    state_ = MeshState::kInvalid;
    instance_count_ = contract::prim::InstanceCount();
    invalid_reason_ = std::move(converted.error());
    return;
  }
  state_ = MeshState::kConverted;
  mesh_ = std::move(converted->mesh);
  normals_ = converted->normals;
  point_count_ = PointsIn(mesh_.points.front());
  ReadDisplayColor(delegate);
  ReadEmission(delegate);
  material_subsets_ = MaterialSubsets(source.topology);
  AssignTriangleMaterials();
}

std::expected<ConvertedMesh, std::string> MeshPrim::Dice(
    const SourceMesh& source) const {
  // A dicing reads both clocks at each end
  // (include/umbra/render/frontend/delegate/sync_counter.h).
  const DicingInstant start = DicingNow();
  auto diced = RefineMesh(source, meters_per_unit_, *dicing_, instances_);
  const DicingInstant end = DicingNow();
  if (diced.has_value()) {
    counter_->AddDicing({
        .start = start,
        .end = end,
        .cage_triangles = diced->refine.cage_triangles,
        .triangles =
            contract::metric::TriangleCount(diced->mesh.triangles.size()),
    });
    LogDiced(*diced, end.wall - start.wall);
  }
  return diced;
}

MeshPrim::PointsConversion MeshPrim::ConvertPointsAlone(
    pxr::HdSceneDelegate& delegate) {
  const std::optional<pxr::HdExtComputationPrimvarDescriptor> computed =
      ComputedPointsOf(delegate, GetId());
  const pxr::VtValue frame = PointsAtFrame(delegate, GetId(), computed);
  Motion<std::vector<base::math::Pointf<base::math::Object>>> motion =
      SamplePoints(delegate, GetId(), computed, frame, *shutter_);
  // A change in whether the points move, or in how, changes the instances'
  // blur too.
  if (motion.outcome != points_outcome_) {
    return PointsConversion::kWholeNeeded;
  }
  auto points = ConvertPoints(frame, motion.samples, meters_per_unit_);
  if (!points.has_value() || PointsIn(points->front()) != point_count_) {
    return PointsConversion::kWholeNeeded;
  }
  mesh_.points = std::move(*points);
  return PointsConversion::kConverted;
}

namespace {

// Gives the faces of `subset` the material `index` in `face_materials`.
// Faces out of range are left out. A face in several subsets takes the
// last.
void MarkFaces(const MaterialSubset& subset, std::uint32_t index,
               std::vector<std::uint32_t>& face_materials) {
  for (const std::uint32_t face : subset.faces) {
    if (face < face_materials.size()) {
      face_materials.at(face) = index;
    }
  }
}

}  // namespace

void MeshPrim::AssignTriangleMaterials() {
  mesh_.triangle_materials.clear();
  if (material_subsets_.empty()) {
    return;
  }
  // The material of each source face, an index into the mesh's materials.
  std::vector<std::uint32_t> face_materials(mesh_.face_vertex_counts.size(), 0);
  std::uint32_t index = 0;
  for (const MaterialSubset& subset : material_subsets_) {
    MarkFaces(subset, ++index, face_materials);
  }
  mesh_.triangle_materials.reserve(mesh_.source_faces.size());
  for (const std::uint32_t face : mesh_.source_faces) {
    mesh_.triangle_materials.push_back(face_materials.at(face));
  }
}

void MeshPrim::Place(pxr::HdSceneDelegate& delegate) {
  // A mesh whose topology changes within the shutter has no blur at all.
  const scene::Shutter shutter =
      points_outcome_ == MotionOutcome::kTopologyChanges ? scene::Shutter{}
                                                         : *shutter_;
  const Placement<base::math::Object> placement =
      PlaceInstances<base::math::Object>(delegate, GetId(), GetInstancerId(),
                                         shutter);
  placement_outcome_ = placement.outcome;
  instances_ = HostInstances<base::math::Object>(
      placement.instances, meters_per_unit_, KeepPrimvars::kYes);
  instance_count_ = contract::prim::InstanceCount(instances_.size());
}

void MeshPrim::ReadEmission(pxr::HdSceneDelegate& delegate) {
  emission_notes_.clear();
  mesh_.emission = ReadMeshLight(delegate, GetId(), emission_notes_);
}

void MeshPrim::KeepChanged() {
  using contract::prim::HasAny;
  const scene::MeshMemberFlags& members = scene::kMeshMembers;
  // What the commit does not hand over need not wait for it in memory.
  if (!HasAny(changes_, members.points)) {
    mesh_.points = {};
  }
  if (!HasAny(changes_, members.topology)) {
    mesh_.triangles = {};
    mesh_.source_faces = {};
    mesh_.face_vertex_counts = {};
  }
  if (!HasAny(changes_, members.primvars)) {
    mesh_.normals = {};
    mesh_.primvars = {};
  }
  if (!HasAny(changes_, members.materials)) {
    mesh_.triangle_materials = {};
  }
  if (!HasAny(changes_, members.instances)) {
    instances_ = {};
  }
  if (!HasAny(changes_, members.emission)) {
    mesh_.emission.reset();
  }
}

void MeshPrim::FreeHostCopy() {
  // The path stays, since an update names its prim.
  std::string path = std::move(mesh_.path);
  mesh_ = {};
  mesh_.path = std::move(path);
  instances_ = {};
  changes_ = contract::prim::ChangeFlags::kNone;
}

pxr::HdDirtyBits MeshPrim::_PropagateDirtyBits(pxr::HdDirtyBits bits) const {
  return bits;
}

void MeshPrim::_InitRepr(const pxr::TfToken& /*repr*/,
                         pxr::HdDirtyBits* /*dirty_bits*/) {
  // umbra draws no repr. It only syncs.
}

}  // namespace umbra::render::frontend::delegate
