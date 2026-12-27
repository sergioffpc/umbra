// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a mesh made of polygons becomes its host copy.
// include/umbra/render/frontend/delegate/mesh.h explains faces, triangles, the
// front, primvars and normals. include/umbra/render/frontend/delegate/primvar.h
// says how a primvar is read, and
// include/umbra/render/frontend/delegate/meters.h how lengths become meters.
//
// 1. Convert the points to meters. They must be point3f[], three floats each.
// 2. Check the topology. Every face has three points or more, the counts add up
//    to the number of indices, and every index names a point.
// 3. Cut the faces into fans of triangles. Leave out the holes, and turn the
//    triangles of a leftHanded mesh around. Remember which face-vertex each
//    corner of a triangle came from, for the faceVarying primvars.
// 4. Read each primvar. Its interpolation gives its rate, and its type gives
//    its numbers. Integers stay integers, and any other number becomes a float.
//    A primvar of a type that umbra does not take is dropped, with a debug
//    message. One with the wrong number of values fails the mesh.
// 5. Replace indices by the values they pick. A faceVarying primvar keeps its
//    indices, as three per triangle, found through the corners of step 3.
// 6. Take the normals that the scene gives, if they are usable. Otherwise
//    compute smooth ones, from the points at the frame.
// 7. Store the points as one array per motion sample, or as the frame's alone.

#include "umbra/render/frontend/delegate/mesh.h"

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/meshTopology.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/pxOsd/tokens.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/core/proto.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/contract/prim/prototype.h"
#include "umbra/render/frontend/delegate/gf.h"
#include "umbra/render/frontend/delegate/meters.h"
#include "umbra/render/frontend/delegate/primvar.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::delegate {
namespace {

using scene::HostBuffer;

// A polygon mesh's topology, checked, and fanned into triangles.
struct Triangulation {
  // The vertices of each source face, holes included, 3 or more each.
  HostBuffer<std::uint32_t> face_vertex_counts;
  // Point indices, counterclockwise seen from the front.
  HostBuffer<scene::Triangle> triangles;
  // The source face of each triangle.
  HostBuffer<std::uint32_t> source_faces;
  // The face-vertex of each triangle corner, three per triangle.
  std::vector<std::uint32_t> corners;
  // The count of face-vertices, as many values as a faceVarying primvar
  // needs.
  std::size_t face_vertices = 0;
  // The count of points, as many values as a vertex or varying primvar
  // needs.
  std::size_t points = 0;
};

// The face-vertex counts, checked. Each is three or more, and they add up to
// `index_count`, the count of faceVertexIndices. A face of fewer than three
// points has no area. Counts that do not add up leave faces without their
// points.
std::expected<HostBuffer<std::uint32_t>, std::string> CheckedCounts(
    const pxr::VtIntArray& counts, std::size_t index_count) {
  HostBuffer<std::uint32_t> checked;
  checked.reserve(counts.size());
  std::size_t total = 0;
  for (const int count : counts) {
    if (count < 3) {
      return std::unexpected(
          std::format("a face of {} vertices, fewer than 3", count));
    }
    checked.push_back(static_cast<std::uint32_t>(count));
    total += static_cast<std::size_t>(count);
  }
  if (total != index_count) {
    return std::unexpected(
        std::format("faceVertexCounts add up to {}, for {} faceVertexIndices",
                    total, index_count));
  }
  return checked;
}

// Whether each face is a hole: 1 for a hole, 0 otherwise. Hole indices out
// of range name no face.
std::vector<std::uint8_t> HoleMarks(const pxr::VtIntArray& holes,
                                    std::span<const std::uint32_t> counts) {
  std::vector<std::uint8_t> marks(counts.size(), 0);
  for (const std::uint32_t hole : HolesOf(holes, FacesOf(counts))) {
    marks.at(hole) = 1;
  }
  return marks;
}

// Fans the faces into triangles, counterclockwise. The triangles of a
// leftHanded mesh are flipped. Holes give none.
void Fan(const pxr::HdMeshTopology& topology,
         const std::vector<std::uint32_t>& indices, Triangulation& out) {
  const bool flip = topology.GetOrientation() == pxr::HdTokens->leftHanded;
  const std::vector<std::uint8_t> holes =
      HoleMarks(topology.GetHoleIndices(), out.face_vertex_counts);
  std::uint32_t first = 0;
  for (std::uint32_t face = 0; face < out.face_vertex_counts.size(); ++face) {
    const std::uint32_t count = out.face_vertex_counts.at(face);
    // The fan from the face's first face-vertex has n − 2 triangles. A hole
    // has none.
    for (std::uint32_t i = 1; holes.at(face) == 0 && i + 1 < count; ++i) {
      // Swapping the last two corners reverses a clockwise triangle.
      const std::uint32_t second = first + (flip ? i + 1 : i);
      const std::uint32_t third = first + (flip ? i : i + 1);
      out.corners.insert(out.corners.end(), {first, second, third});
      out.triangles.push_back(
          {indices.at(first), indices.at(second), indices.at(third)});
      out.source_faces.push_back(face);
    }
    first += count;
  }
}

// Checks the topology of a mesh of `point_count` points and fans it into
// triangles.
std::expected<Triangulation, std::string> Triangulate(
    const pxr::HdMeshTopology& topology,
    contract::prim::PointCount point_count) {
  auto polygons = CheckTopology(topology, point_count);
  if (!polygons.has_value()) {
    return std::unexpected(polygons.error());
  }
  Triangulation triangulation;
  triangulation.face_vertex_counts = std::move(polygons->face_vertex_counts);
  triangulation.face_vertices = polygons->indices.size();
  triangulation.points = point_count.Value();
  Fan(topology, polygons->indices, triangulation);
  return triangulation;
}

// The elements a primvar at `rate` needs on a mesh: 1, one per source face,
// one per point, or one per face-vertex.
ElementCount Needed(scene::PrimvarRate rate, const Triangulation& shape) {
  switch (rate) {
    case scene::PrimvarRate::kConstant:
      return ElementCount(1);
    case scene::PrimvarRate::kPerFace:
      return ElementCount(shape.face_vertex_counts.size());
    case scene::PrimvarRate::kPerVertex:
      return ElementCount(shape.points);
    case scene::PrimvarRate::kPerCorner:
      return ElementCount(shape.face_vertices);
  }
  return {};
}

// The index of the value of each triangle corner of a face-varying primvar.
// Each corner takes the value of its face-vertex. There are three per
// triangle, in the triangle's order.
std::expected<HostBuffer<std::uint32_t>, std::string> CornerIndices(
    const Values& values, const SourcePrimvar& source,
    const Triangulation& shape) {
  const auto face_vertex_values =
      FaceVertexValues(values, source, ElementCount(shape.face_vertices));
  if (!face_vertex_values.has_value()) {
    return std::unexpected(face_vertex_values.error());
  }
  HostBuffer<std::uint32_t> indices;
  indices.reserve(shape.corners.size());
  for (const std::uint32_t corner : shape.corners) {
    indices.push_back(face_vertex_values->at(corner));
  }
  return indices;
}

// A primvar of a polygon mesh at the rates devices take. Empty for a primvar
// it drops. Fails when the count does not match the rate, or an index is
// out of range.
std::expected<std::optional<scene::Primvar>, std::string> ConvertPrimvar(
    const SourcePrimvar& source, const Triangulation& shape,
    std::string_view path) {
  std::optional<Classified> classified = Classify(source, path);
  if (!classified.has_value()) {
    return std::nullopt;
  }
  const scene::PrimvarRate rate = classified->rate;
  Values& values = classified->values;
  scene::Primvar primvar;
  primvar.name = source.name.GetString();
  primvar.rate = rate;
  if (rate == scene::PrimvarRate::kPerCorner) {
    auto indices = CornerIndices(values, source, shape);
    if (!indices.has_value()) {
      return std::unexpected(indices.error());
    }
    primvar.indices = std::move(*indices);
  } else {
    auto elements =
        Elements(std::move(values), source, rate, Needed(rate, shape));
    if (!elements.has_value()) {
      return std::unexpected(elements.error());
    }
    values = std::move(*elements);
  }
  primvar.components = values.components;
  primvar.values = std::move(values.numbers);
  return primvar;
}

// `source`, points in the stage's units, converted to meters at the stride
// devices read.
HostBuffer<scene::Float3> InMeters(const pxr::VtVec3fArray& source,
                                   MetersPerUnit meters_per_unit) {
  HostBuffer<scene::Float3> points;
  points.reserve(source.size());
  for (const pxr::GfVec3f& point : source) {
    points.push_back({
        .value = PointInMeters(PointOf<base::math::Object, float>(point),
                               meters_per_unit),
        .padding = 0.0F,
    });
  }
  return points;
}

// `source`, points of a motion sample in the stage's units, converted to
// meters.
HostBuffer<scene::Float3> InMeters(
    std::span<const base::math::Pointf<base::math::Object>> source,
    MetersPerUnit meters_per_unit) {
  HostBuffer<scene::Float3> points;
  points.reserve(source.size());
  for (const base::math::Pointf<base::math::Object>& point : source) {
    points.push_back({
        .value = PointInMeters(point, meters_per_unit),
        .padding = 0.0F,
    });
  }
  return points;
}

// Smooth normals per point, in object space, from `points` at one time. Each
// is the unit sum of the area-weighted normals of the triangles around the
// point. A point on no triangle gets zero.
scene::Primvar SmoothNormals(const HostBuffer<scene::Float3>& points,
                             const HostBuffer<scene::Triangle>& triangles) {
  // Sums of normals, not normalized yet, so they are vectors.
  std::vector<base::math::Vectorf<base::math::Object>> sums(points.size());
  for (const auto& [first, second, third] : triangles) {
    const base::math::Pointf<base::math::Object>& origin =
        points.at(first).value;
    // Not normalized. Its length, twice the triangle's area, is the weight.
    const base::math::Vectorf<base::math::Object> normal = Cross(
        points.at(second).value - origin, points.at(third).value - origin);
    for (const std::uint32_t vertex : {first, second, third}) {
      sums.at(vertex) = sums.at(vertex) + normal;
    }
  }
  HostBuffer<float> numbers;
  numbers.reserve(sums.size() * 3);
  for (const base::math::Vectorf<base::math::Object>& sum : sums) {
    // A point on no triangle, or on degenerate ones only, sums to zero.
    // Zero has no normal, so the point keeps the zero vector.
    const base::math::Vectorf<base::math::Object> normal =
        sum == base::math::Vectorf<base::math::Object>()
            ? sum
            : base::math::Normalf<base::math::Object>::Along(sum).AsVector();
    numbers.insert(numbers.end(), {normal.x(), normal.y(), normal.z()});
  }
  return {
      .name = "normals",
      .rate = scene::PrimvarRate::kPerVertex,
      .components = contract::prim::ComponentCount(3),
      .values = std::move(numbers),
      .indices = {},
  };
}

// Whether `primvar` can be a mesh's normals: floats, three components, and
// not constant. A constant normal would shade a curved mesh flat, in one
// direction. So it is not taken.
bool IsNormals(const scene::Primvar& primvar) {
  return primvar.rate != scene::PrimvarRate::kConstant &&
         primvar.components == contract::prim::ComponentCount(3) &&
         std::holds_alternative<HostBuffer<float>>(primvar.values);
}

// Takes the authored normals, unless they cannot be normals. Otherwise, or
// when there are none, computes smooth normals from `points`. Returns which
// it did.
NormalsSource SetNormals(std::optional<scene::Primvar> authored,
                         const HostBuffer<scene::Float3>& points,
                         scene::Mesh& mesh) {
  if (authored.has_value() && IsNormals(*authored)) {
    mesh.normals = std::move(*authored);
    return NormalsSource::kAuthored;
  }
  if (authored.has_value()) {
    UMBRA_LOG_DEBUG(kUsd,
                    "{}: normals not float3 per point, face or corner; "
                    "smooth ones computed",
                    mesh.path);
  }
  mesh.normals = SmoothNormals(points, mesh.triangles);
  return NormalsSource::kComputed;
}

// Converts the primvars of `source` into `mesh`, and returns the normals
// apart. A mesh that asks for subdivision ignores its normals, so they are
// empty. The skinning inputs are left out.
std::expected<std::optional<scene::Primvar>, std::string> ConvertPrimvars(
    const SourceMesh& source, const Triangulation& shape, scene::Mesh& mesh) {
  std::optional<scene::Primvar> normals;
  const bool ignores_normals = IsSubdivided(source.topology);
  for (const SourcePrimvar& primvar : source.primvars) {
    if (primvar.name == pxr::HdTokens->points || IsSkinningInput(primvar) ||
        (ignores_normals && primvar.name == pxr::HdTokens->normals)) {
      continue;
    }
    auto converted = ConvertPrimvar(primvar, shape, source.path);
    if (!converted.has_value()) {
      return std::unexpected(converted.error());
    }
    if (!converted->has_value()) {
      continue;
    }
    if (primvar.name == pxr::HdTokens->normals) {
      normals = std::move(*converted);
    } else {
      mesh.primvars.push_back(std::move(**converted));
    }
  }
  return normals;
}

}  // namespace

std::expected<contract::prim::PointCount, std::string> CountPoints(
    std::span<const scene::Float3> points) {
  if (points.size() > std::numeric_limits<std::uint32_t>::max()) {
    return std::unexpected(std::string("more than 2^32 points"));
  }
  return contract::prim::PointCount(static_cast<std::uint32_t>(points.size()));
}

contract::prim::FaceCount FacesOf(
    std::span<const std::uint32_t> face_vertex_counts) {
  return contract::prim::FaceCount(
      static_cast<std::uint32_t>(face_vertex_counts.size()));
}

std::vector<std::uint32_t> HolesOf(const pxr::VtIntArray& holes,
                                   contract::prim::FaceCount face_count) {
  std::vector<std::uint32_t> faces;
  for (const int hole : holes) {
    if (std::cmp_greater_equal(hole, 0) &&
        std::cmp_less(hole, face_count.Value())) {
      faces.push_back(static_cast<std::uint32_t>(hole));
    }
  }
  return faces;
}

std::expected<Polygons, std::string> CheckTopology(
    const pxr::HdMeshTopology& topology,
    contract::prim::PointCount point_count) {
  const pxr::VtIntArray& face_vertex_indices = topology.GetFaceVertexIndices();
  auto counts =
      CheckedCounts(topology.GetFaceVertexCounts(), face_vertex_indices.size());
  if (!counts.has_value()) {
    return std::unexpected(counts.error());
  }
  if (face_vertex_indices.size() > std::numeric_limits<std::uint32_t>::max()) {
    return std::unexpected(std::string("more than 2^32 face vertices"));
  }
  auto indices =
      CheckedIndices(face_vertex_indices, point_count, "faceVertexIndices");
  if (!indices.has_value()) {
    return std::unexpected(indices.error());
  }
  return Polygons{
      .face_vertex_counts = std::move(*counts),
      .indices = std::move(*indices),
  };
}

std::expected<HostBuffer<scene::Float3>, std::string> PointsInMeters(
    const pxr::VtValue& value, MetersPerUnit meters_per_unit) {
  if (!value.IsHolding<pxr::VtVec3fArray>()) {
    return std::unexpected(
        std::format("points of type {}, not point3f[]", value.GetTypeName()));
  }
  return InMeters(value.UncheckedGet<pxr::VtVec3fArray>(), meters_per_unit);
}

std::vector<HostBuffer<scene::Float3>> MotionInMeters(
    std::span<const std::vector<base::math::Pointf<base::math::Object>>> motion,
    MetersPerUnit meters_per_unit) {
  std::vector<HostBuffer<scene::Float3>> samples;
  samples.reserve(motion.size());
  for (const std::vector<base::math::Pointf<base::math::Object>>& sample :
       motion) {
    samples.push_back(InMeters(sample, meters_per_unit));
  }
  return samples;
}

bool IsSubdivided(const pxr::HdMeshTopology& topology) {
  const pxr::TfToken scheme = topology.GetScheme();
  return !scheme.IsEmpty() && scheme != pxr::PxOsdOpenSubdivTokens->none;
}

std::expected<ConvertedMesh, std::string> ConvertMesh(
    const SourceMesh& source, MetersPerUnit meters_per_unit) {
  auto points = PointsInMeters(source.points, meters_per_unit);
  if (!points.has_value()) {
    return std::unexpected(points.error());
  }
  const auto point_count = CountPoints(*points);
  if (!point_count.has_value()) {
    return std::unexpected(point_count.error());
  }
  auto triangulation = Triangulate(source.topology, *point_count);
  if (!triangulation.has_value()) {
    return std::unexpected(triangulation.error());
  }
  ConvertedMesh converted;
  scene::Mesh& mesh = converted.mesh;
  mesh.path = source.path;
  mesh.sidedness = source.sidedness;
  auto normals = ConvertPrimvars(source, *triangulation, mesh);
  if (!normals.has_value()) {
    return std::unexpected(normals.error());
  }
  if (umbra::proto::Enabled()) {
    std::vector<float> uv;
    for (const std::uint32_t count : triangulation->face_vertex_counts) {
      for (std::uint32_t corner = 0; corner < count; ++corner) {
        uv.push_back(corner == 1 || corner == 2 ? 1.0F : 0.0F);
        uv.push_back(corner >= 2 ? 1.0F : 0.0F);
      }
    }
    mesh.primvars.push_back({
        .name = umbra::proto::kFaceUv,
        .rate = scene::PrimvarRate::kPerCorner,
        .components = contract::prim::ComponentCount(2),
        .values = std::move(uv),
        .indices = {triangulation->corners.begin(),
                    triangulation->corners.end()},
    });
  }
  mesh.triangles = std::move(triangulation->triangles);
  mesh.source_faces = std::move(triangulation->source_faces);
  mesh.face_vertex_counts = std::move(triangulation->face_vertex_counts);
  // Computed normals come from the frame's points, whatever the motion.
  converted.normals = SetNormals(std::move(*normals), *points, mesh);
  if (source.point_motion.empty()) {
    mesh.points.push_back(std::move(*points));
  } else {
    mesh.points = MotionInMeters(source.point_motion, meters_per_unit);
  }
  return converted;
}

std::expected<std::vector<HostBuffer<scene::Float3>>, std::string>
ConvertPoints(
    const pxr::VtValue& points,
    std::span<const std::vector<base::math::Pointf<base::math::Object>>> motion,
    MetersPerUnit meters_per_unit) {
  if (!motion.empty()) {
    return MotionInMeters(motion, meters_per_unit);
  }
  auto frame = PointsInMeters(points, meters_per_unit);
  if (!frame.has_value()) {
    return std::unexpected(frame.error());
  }
  std::vector<HostBuffer<scene::Float3>> samples;
  samples.push_back(std::move(*frame));
  return samples;
}

}  // namespace umbra::render::frontend::delegate
