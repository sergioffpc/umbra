// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The mesh prim: the object that Hydra creates for each mesh of the scene, and
// syncs as the mesh changes.
//
// A first sync reads everything about the mesh and converts it. In the next
// frame, perhaps only its color changed. Converting a mesh of ten million
// triangles again for that would be a waste, and so would sending it to every
// device again. So a later sync converts only what Hydra marks dirty
// (include/umbra/render/frontend/delegate/hydra.h). It records what that was as
// change flags, for the commit.
//
// The parts of the work are explained elsewhere:
//
// - triangles, primvars and normals:
//   include/umbra/render/frontend/delegate/mesh.h;
// - smooth surfaces, cut into triangles for the view:
//   include/umbra/render/frontend/subdivision/subdivision.h and
//   include/umbra/render/frontend/subdivision/dicing.h;
// - motion while the shutter is open:
//   include/umbra/render/frontend/delegate/motion.h;
// - instances: include/umbra/render/frontend/delegate/instancer.h.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/mesh.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/render/frontend/delegate/light.h"
#include "umbra/render/frontend/delegate/mesh.h"
#include "umbra/render/frontend/delegate/motion_samples.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/scene/host_copy.h"
#include "umbra/render/frontend/subdivision/dicing.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// What the sync of a mesh gave.
enum class MeshState : std::uint8_t {
  // The mesh was not synced, because its purpose is not rendered.
  kNotSynced,
  // The mesh is invisible.
  kInvisible,
  // The mesh is converted into its host copy, with its instances.
  kConverted,
  // The mesh is invalid, and dropped.
  kInvalid,
};

// Some of a mesh's faces, which take a material of their own. USD calls such a
// set of faces a GeomSubset.
struct MaterialSubset {
  // The path of the material the subset's faces take instead of the
  // mesh's.
  pxr::SdfPath material;
  // The faces the subset holds, as indices of the mesh's original polygons.
  std::vector<std::uint32_t> faces;
};

// Whether a mesh has a displayColor primvar. It decides the material of a
// mesh with no material bound: the display color material, or the fallback
// one.
enum class DisplayColor : std::uint8_t {
  // No displayColor. The mesh takes the fallback material.
  kAbsent,
  // A displayColor, converted into ACEScg among the mesh's primvars.
  kPresent,
};

// The dirty bit of a mesh whose light changed. USD marks a mesh that glows with
// the MeshLightAPI. Hydra has no bit for it. The render delegate maps a change
// of a mesh's light data source to this one.
inline constexpr pxr::HdDirtyBits kDirtyEmission =
    pxr::HdChangeTracker::CustomBitsBegin;

// Has Hydra mark a mesh kDirtyEmission when its light data source changes,
// since no dirty bit of Hydra's names that change. The mapping lives in
// Hydra, for the whole process and every mesh rprim. It adds to Hydra's own
// mappings.
void MapEmissionToDirtyBit();

// A Mesh prim. When it is visible and valid, it syncs into its host copy, with
// its instances. The instances are those its instancer places, flattened, or
// one of its own when it has no instancer. Spheres, cubes and the like reach it
// as meshes.
//
// - Points. The points may be the result of an ext computation, a calculation
//   that Hydra runs, as for a character's skin that follows its bones. The mesh
//   then takes them from the computation's output.
// - Motion. The points and the transform are sampled over the shutter.
// - Color. The displayColor is converted into ACEScg.
// - Materials. The mesh takes the material bound to it. Each GeomSubset bound
//   to a material keeps that material. Each triangle gets the index of its
//   material: 0 for the mesh's own, i + 1 for that of the i-th subset.
// - Emission. A mesh light's emission is read as a Light's is, and every
//   instance emits it.
// - Subdivision. A mesh that asks for subdivision is placed first. Then it is
//   refined for the dicing view, on the instance that looks largest
//   (RefineMesh).
//
// A sync may find the mesh placed and visible, with one instance or more. That
// sync converts only what Hydra marked dirty, and records it as change flags:
//
//   dirty                              change flags
//   transform, or instancer's          kPlacement
//   points                             kPoints, and kPrimvars when the
//                                      normals are computed from them
//   primvars or normals                kPrimvars, and kMaterials when the
//                                      mesh gains or loses a displayColor
//   material                           kMaterials
//   topology or sidedness              kTopology, kPrimvars, kMaterials
//   MeshLightAPI                       kEmission
//
// The host copy then holds only the members that those flags name. Any other
// sync converts all of the mesh.
//
// A subdivided mesh is refined again in two cases:
//
// - its topology, subdivision tags, points, primvars, placement or sidedness
//   are dirty;
// - the render delegate has it refined for a new dicing view.
//
// The refinement gives new triangles, so it sets kTopology, kPrimvars and
// kMaterials. It also sets kPlacement when the placement, or the outcome of the
// points' sampling, changed, and kEmission when the MeshLightAPI is dirty.
class MeshPrim final : public pxr::HdMesh {
 public:
  // Counts the prim's syncs into `counter`, and scales its lengths by
  // `meters_per_unit`. `shutter` and `dicing` are chosen before it syncs.
  MeshPrim(const pxr::SdfPath& prim_id, SyncCounter& counter,
           MetersPerUnit meters_per_unit,
           const scene::Shutter& shutter UMBRA_LIFETIMEBOUND,
           const subdivision::DicingView& dicing UMBRA_LIFETIMEBOUND);

  [[nodiscard]] pxr::HdDirtyBits GetInitialDirtyBitsMask() const override;
  void Sync(pxr::HdSceneDelegate* delegate,
            pxr::HdRenderParam* UMBRA_NULLABLE render_param,
            pxr::HdDirtyBits* dirty_bits, const pxr::TfToken& repr) override;

  // What the last sync gave.
  [[nodiscard]] MeshState state() const { return state_; }
  // Whether the mesh is converted, and refined from a subdivision surface.
  [[nodiscard]] bool IsRefined() const {
    return state_ == MeshState::kConverted && !subdivision_scheme_.empty();
  }
  // Why the mesh is invalid, for the warning. Stale unless state() is
  // kInvalid.
  [[nodiscard]] const std::string& invalid_reason() const UMBRA_LIFETIMEBOUND {
    return invalid_reason_;
  }
  // What sampling did with the mesh's motion, once converted. It is the more
  // severe of the points' outcome and the placement's.
  [[nodiscard]] MotionOutcome motion_outcome() const {
    return std::max(points_outcome_, placement_outcome_);
  }
  // What the MeshLightAPI authors that umbra does not take, as of the last
  // reading of the emission.
  [[nodiscard]] const std::vector<LightNote>& emission_notes() const
      UMBRA_LIFETIMEBOUND {
    return emission_notes_;
  }
  // Whether the surface emits light through its MeshLightAPI, once
  // converted.
  [[nodiscard]] bool IsLight() const { return mesh_.emission.has_value(); }
  // Whether the mesh has a displayColor, once converted.
  [[nodiscard]] DisplayColor display_color() const { return display_color_; }
  // What the host copy holds since it was last committed. scene::kWholeMesh
  // when a sync converted all of it. The members of its updates otherwise.
  // kNone when the mesh did not sync since.
  [[nodiscard]] contract::prim::ChangeFlags changes() const { return changes_; }
  // The host copy, once converted. The commit gives its materials.
  [[nodiscard]] scene::Mesh& mesh() UMBRA_LIFETIMEBOUND { return mesh_; }
  // The mesh's GeomSubsets bound to a material, once converted.
  [[nodiscard]] const std::vector<MaterialSubset>& material_subsets() const
      UMBRA_LIFETIMEBOUND {
    return material_subsets_;
  }
  // The mesh's instances, once placed. Each has its object-to-world
  // transforms in meters, one per motion sample, and its own primvars.
  // Empty when the instancer places none.
  [[nodiscard]] const std::vector<scene::Instance>& instances() const
      UMBRA_LIFETIMEBOUND {
    return instances_;
  }
  // The count of instances at the last placement. The host copy no longer
  // holds them once committed.
  [[nodiscard]] contract::prim::InstanceCount instance_count() const {
    return instance_count_;
  }
  // Frees the host copy, once committed.
  void FreeHostCopy();
  // Refines the mesh again for a changed dicing view, through the scene
  // delegate it last synced from. The caller calls it when the mesh is
  // refined and placed, and Hydra will not sync it for a change that
  // refines it anyway. Hydra syncs the rprims in parallel only after the
  // tasks, which choose the view. Meshes may refine in parallel, each its
  // own.
  void RefineForView();

 protected:
  // NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp): the
  // names of the methods OpenUSD has rprims override.
  [[nodiscard]] pxr::HdDirtyBits _PropagateDirtyBits(
      pxr::HdDirtyBits bits) const override;
  void _InitRepr(const pxr::TfToken& repr,
                 pxr::HdDirtyBits* dirty_bits) override;
  // NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)

 private:
  // Logs the sync at trace level, with the mesh's size when converted
  // whole.
  void LogSync() const;
  // Logs `diced`, which took `time`, at trace level. The line gives the
  // faces of the cage, the range of edge rates, the rounds, the triangles
  // and the longest edge.
  void LogDiced(const ConvertedMesh& diced,
                std::chrono::steady_clock::duration time) const;
  // Refines `source` for the dicing view on its instances, which are placed
  // first. Times the dicing into the counter, and logs it.
  [[nodiscard]] std::expected<ConvertedMesh, std::string> Dice(
      const SourceMesh& source) const;
  // Converts the whole mesh.
  void Convert(pxr::HdSceneDelegate& delegate);
  // Converts what `bits` mark dirty, once placed.
  void Update(pxr::HdSceneDelegate& delegate, pxr::HdDirtyBits bits);
  // Places the mesh again and refines it again, once placed. `bits` tell
  // what else changed.
  void Refine(pxr::HdSceneDelegate& delegate, pxr::HdDirtyBits bits);
  // The members of the host copy that `bits` dirty. kPoints brings kPrimvars
  // with it when the normals are computed.
  [[nodiscard]] contract::prim::ChangeFlags DirtiedOf(
      pxr::HdDirtyBits bits) const;
  // Converts the geometry again, with `dirtied` dirty, and returns what
  // changed. Empty when the mesh no longer converts.
  std::optional<contract::prim::ChangeFlags> ReconvertGeometry(
      pxr::HdSceneDelegate& delegate, contract::prim::ChangeFlags dirtied);
  // Converts what `bits` mark dirty, except the placement, and returns the
  // update's flags. When only the points changed, and keep their count, it
  // converts the points alone. Otherwise it converts all the geometry.
  // Empty when the mesh turns out invalid.
  std::optional<contract::prim::ChangeFlags> UpdateGeometry(
      pxr::HdSceneDelegate& delegate, pxr::HdDirtyBits bits);
  // What converting the points alone gave.
  enum class PointsConversion : std::uint8_t {
    // The host copy's points are replaced. Nothing else changed.
    kConverted,
    // The points' count, or the outcome of their sampling, changed. The
    // whole mesh must be converted.
    kWholeNeeded,
  };

  // Converts the geometry, the primvars and the materials of the triangles.
  // The mesh is then converted, or invalid. A subdivided mesh is placed
  // first.
  void ConvertGeometry(pxr::HdSceneDelegate& delegate);
  // The mesh as the scene delegate gives it, with its points sampled over the
  // shutter. Records whether the points move.
  SourceMesh ReadSource(pxr::HdSceneDelegate& delegate);
  // Converts the display color into the mesh's primvars and records
  // whether it has one.
  void ReadDisplayColor(pxr::HdSceneDelegate& delegate);
  // Converts the points alone.
  PointsConversion ConvertPointsAlone(pxr::HdSceneDelegate& delegate);
  // Gives each triangle of the host copy the index of its material, from the
  // subsets.
  void AssignTriangleMaterials();
  // Places the instances, from the mesh's transform and its instancer's,
  // over the shutter.
  void Place(pxr::HdSceneDelegate& delegate);
  // Frees the members of the host copy that the changes do not name.
  void KeepChanged();
  // Reads the emission into the host copy, and its notes.
  void ReadEmission(pxr::HdSceneDelegate& delegate);

  // Where the syncs are counted. The render delegate owns it, and it
  // outlives the prim.
  SyncCounter* counter_;
  // The stage's meters per unit, fixed for the prim's life. See
  // include/umbra/render/frontend/delegate/meters.h.
  MetersPerUnit meters_per_unit_;
  // The render delegate's shutter, chosen before the rprims sync. It changes
  // between frames.
  const scene::Shutter* shutter_;
  // The render delegate's dicing view, chosen in the render task's sync.
  const subdivision::DicingView* dicing_;
  // The scene delegate of the last sync.
  pxr::HdSceneDelegate* UMBRA_NULLABLE delegate_ = nullptr;
  // See state().
  MeshState state_ = MeshState::kNotSynced;
  // What sampling the points did. kTopologyChanges also stills the
  // instances.
  MotionOutcome points_outcome_ = MotionOutcome::kSampled;
  // What sampling the instances' transforms did.
  MotionOutcome placement_outcome_ = MotionOutcome::kSampled;
  // Whether the normals follow the points. If so, a change of points also
  // changes the primvars.
  NormalsSource normals_ = NormalsSource::kAuthored;
  // See display_color().
  DisplayColor display_color_ = DisplayColor::kAbsent;
  // The count of the host copy's points at the last conversion, refined
  // points when subdivided. A change of count needs a whole conversion.
  contract::prim::PointCount point_count_;
  // See instance_count().
  contract::prim::InstanceCount instance_count_;
  // See changes().
  contract::prim::ChangeFlags changes_ = contract::prim::ChangeFlags::kNone;
  // The subdivisionScheme the mesh asks for, once synced. Empty for none.
  std::string subdivision_scheme_;
  // See invalid_reason().
  std::string invalid_reason_;
  // See mesh().
  scene::Mesh mesh_;
  // See material_subsets().
  std::vector<MaterialSubset> material_subsets_;
  // See instances().
  std::vector<scene::Instance> instances_;
  // See emission_notes().
  std::vector<LightNote> emission_notes_;
};

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
