// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file describes a cage to OpenSubdiv's Far layer, which keeps the
// topology that the faces' limit surfaces are evaluated from. The contract is
// in src/render/frontend/subdivision/subdivision_topology.h.
//
// 1. CreateRefiner refuses a cage that OpenSubdiv cannot take: a Loop cage with
//    a face that is not a triangle, or one too large for its int indices.
// 2. Describe copies the cage's indices into arrays of int, and points a
//    descriptor of Far at them. The descriptor names the faces, the holes, the
//    creases and the corners. It has one channel per face-varying primvar.
// 3. Far builds the topology of the cage from the descriptor, with the cage's
//    scheme and rules.

#include "subdivision_topology.h"

#include <opensubdiv/far/topologyDescriptor.h>
#include <opensubdiv/far/topologyRefiner.h>
#include <opensubdiv/far/topologyRefinerFactory.h>
#include <opensubdiv/sdc/options.h>
#include <opensubdiv/sdc/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "subdivision_stencil.h"
#include "umbra/render/frontend/subdivision/subdivision.h"

namespace umbra::render::frontend::subdivision {
namespace {

// OpenSubdiv's Sdc layer, which names the schemes and rules. The other
// layers are listed in src/render/frontend/subdivision/subdivision_stencil.h.
namespace sdc = ::OpenSubdiv::Sdc;

// OpenSubdiv's scheme for `scheme`.
sdc::SchemeType SchemeOf(Scheme scheme) {
  switch (scheme) {
    case Scheme::kBilinear:
      return sdc::SCHEME_BILINEAR;
    case Scheme::kLoop:
      return sdc::SCHEME_LOOP;
    case Scheme::kCatmullClark:
      break;
  }
  return sdc::SCHEME_CATMARK;
}

// OpenSubdiv's boundary rule for `boundary`.
sdc::Options::VtxBoundaryInterpolation BoundaryOf(
    BoundaryInterpolation boundary) {
  switch (boundary) {
    case BoundaryInterpolation::kNone:
      return sdc::Options::VTX_BOUNDARY_NONE;
    case BoundaryInterpolation::kEdgeOnly:
      return sdc::Options::VTX_BOUNDARY_EDGE_ONLY;
    case BoundaryInterpolation::kEdgeAndCorner:
      break;
  }
  return sdc::Options::VTX_BOUNDARY_EDGE_AND_CORNER;
}

// OpenSubdiv's face-varying rule for `interpolation`.
sdc::Options::FVarLinearInterpolation FaceVaryingOf(
    FaceVaryingInterpolation interpolation) {
  switch (interpolation) {
    case FaceVaryingInterpolation::kNone:
      return sdc::Options::FVAR_LINEAR_NONE;
    case FaceVaryingInterpolation::kCornersOnly:
      return sdc::Options::FVAR_LINEAR_CORNERS_ONLY;
    case FaceVaryingInterpolation::kCornersPlus2:
      return sdc::Options::FVAR_LINEAR_CORNERS_PLUS2;
    case FaceVaryingInterpolation::kBoundaries:
      return sdc::Options::FVAR_LINEAR_BOUNDARIES;
    case FaceVaryingInterpolation::kAll:
      return sdc::Options::FVAR_LINEAR_ALL;
    case FaceVaryingInterpolation::kCornersPlus1:
      break;
  }
  return sdc::Options::FVAR_LINEAR_CORNERS_PLUS1;
}

// The rules `cage` is refined by, as OpenSubdiv takes them: the boundary,
// face-varying, creasing and triangle rules.
sdc::Options OptionsOf(const Cage& cage) {
  sdc::Options options;
  options.SetVtxBoundaryInterpolation(BoundaryOf(cage.boundary));
  options.SetFVarLinearInterpolation(FaceVaryingOf(cage.face_varying));
  options.SetCreasingMethod(cage.creasing == Creasing::kChaikin
                                ? sdc::Options::CREASE_CHAIKIN
                                : sdc::Options::CREASE_UNIFORM);
  options.SetTriangleSubdivision(cage.triangles == TriangleSubdivision::kSmooth
                                     ? sdc::Options::TRI_SUB_SMOOTH
                                     : sdc::Options::TRI_SUB_CATMARK);
  return options;
}

// `values` as OpenSubdiv's signed indices. CreateRefiner checks first that
// they fit in an int.
std::vector<int> AsInts(std::span<const std::uint32_t> values) {
  std::vector<int> ints;
  ints.reserve(values.size());
  for (const std::uint32_t value : values) {
    ints.push_back(static_cast<int>(value));
  }
  return ints;
}

// The arrays a TopologyDescriptor points into, and the descriptor. The
// descriptor holds raw pointers into the vectors. So the arrays and the
// descriptor live together, and the vectors must not grow once described.
struct Descriptor {
  // The cage's face_vertex_counts, as ints.
  std::vector<int> counts;
  // The cage's face_vertex_indices, as ints.
  std::vector<int> indices;
  // The cage's holes, as ints.
  std::vector<int> holes;
  // Two point indices per crease, flattened.
  std::vector<int> crease_points;
  // The sharpness of each crease.
  std::vector<float> crease_weights;
  // The point index of each corner.
  std::vector<int> corner_points;
  // The sharpness of each corner.
  std::vector<float> corner_weights;
  // Per face-varying channel, the value index of each face-vertex.
  std::vector<std::vector<int>> value_indices;
  // One per face-varying channel, pointing into `value_indices`.
  std::vector<far::TopologyDescriptor::FVarChannel> channels;
  // What Far builds its topology from.
  far::TopologyDescriptor descriptor;
};

// Fills `arrays` with the creases and corners of `cage`.
void DescribeSharpness(const Cage& cage, Descriptor& arrays) {
  for (const Crease& crease : cage.creases) {
    arrays.crease_points.push_back(static_cast<int>(crease.from.Value()));
    arrays.crease_points.push_back(static_cast<int>(crease.to.Value()));
    arrays.crease_weights.push_back(crease.sharpness);
  }
  for (const Corner& corner : cage.corners) {
    arrays.corner_points.push_back(static_cast<int>(corner.point.Value()));
    arrays.corner_weights.push_back(corner.sharpness);
  }
  far::TopologyDescriptor& descriptor = arrays.descriptor;
  descriptor.numCreases = static_cast<int>(cage.creases.size());
  descriptor.creaseVertexIndexPairs = arrays.crease_points.data();
  descriptor.creaseWeights = arrays.crease_weights.data();
  descriptor.numCorners = static_cast<int>(cage.corners.size());
  descriptor.cornerVertexIndices = arrays.corner_points.data();
  descriptor.cornerWeights = arrays.corner_weights.data();
}

// Fills `arrays` with the face-varying channels of `surface`, one per
// FaceVaryingValues. A channel has the same faces as the cage, and joins them
// in its own way. Where the cage's faces name points, the channel's name
// values. Two faces that name different values at one point are not joined
// there, and that is a seam.
void DescribeFaceVarying(const Surface& surface, Descriptor& arrays) {
  for (const FaceVaryingValues& values : surface.face_varying) {
    arrays.value_indices.push_back(AsInts(values.indices));
  }
  // A second pass points the channels into `value_indices`. That vector no
  // longer grows, so it no longer moves.
  for (std::size_t channel = 0; channel < arrays.value_indices.size();
       ++channel) {
    const FaceVaryingValues& values = ElementOf(surface.face_varying, channel);
    far::TopologyDescriptor::FVarChannel described;
    described.numValues = static_cast<int>(
        values.values.size() / std::max(values.components.Value(), 1U));
    described.valueIndices = arrays.value_indices.at(channel).data();
    arrays.channels.push_back(described);
  }
  arrays.descriptor.numFVarChannels = static_cast<int>(arrays.channels.size());
  arrays.descriptor.fvarChannels = arrays.channels.data();
}

// Fills `arrays` with what OpenSubdiv refines `surface` from.
void Describe(const Surface& surface, Descriptor& arrays) {
  const Cage& cage = surface.cage;
  arrays.counts = AsInts(cage.face_vertex_counts);
  arrays.indices = AsInts(cage.face_vertex_indices);
  arrays.holes = AsInts(cage.holes);
  far::TopologyDescriptor& descriptor = arrays.descriptor;
  descriptor.numVertices = static_cast<int>(cage.points.size());
  descriptor.numFaces = static_cast<int>(arrays.counts.size());
  descriptor.numVertsPerFace = arrays.counts.data();
  descriptor.vertIndicesPerFace = arrays.indices.data();
  descriptor.numHoles = static_cast<int>(arrays.holes.size());
  descriptor.holeIndices = arrays.holes.data();
  descriptor.isLeftHanded = cage.orientation == Orientation::kLeftHanded;
  DescribeSharpness(cage, arrays);
  DescribeFaceVarying(surface, arrays);
}

}  // namespace

std::expected<std::unique_ptr<far::TopologyRefiner>, std::string> CreateRefiner(
    const Surface& surface) {
  const Cage& cage = surface.cage;
  if (cage.scheme == Scheme::kLoop) {
    const auto polygon =
        std::ranges::find_if(cage.face_vertex_counts,
                             [](std::uint32_t count) { return count != 3; });
    if (polygon != cage.face_vertex_counts.end()) {
      return std::unexpected(std::format(
          "loop subdivision of a face of {} vertices, not a triangle",
          *polygon));
    }
  }
  if (cage.points.size() > std::numeric_limits<int>::max() ||
      cage.face_vertex_indices.size() > std::numeric_limits<int>::max()) {
    return std::unexpected(std::string("too large to subdivide"));
  }
  // Far copies what it needs, so `arrays` may go once the refiner exists.
  Descriptor arrays;
  Describe(surface, arrays);
  using Factory = far::TopologyRefinerFactory<far::TopologyDescriptor>;
  std::unique_ptr<far::TopologyRefiner> refiner(Factory::Create(
      arrays.descriptor,
      Factory::Options(SchemeOf(cage.scheme), OptionsOf(cage))));
  if (refiner == nullptr) {
    return std::unexpected(std::string("OpenSubdiv rejects its topology"));
  }
  return refiner;
}

}  // namespace umbra::render::frontend::subdivision
