// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A primvar as Hydra gives it, read into numbers at a rate: its values by
// type, its rate from its interpolation, its indices resolved into
// elements. What each interpolation means on a mesh, and the rate a device
// reads it at: see src/delegate/mesh.h.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/enums.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "host_copy.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// A primvar of a mesh, as Hydra gives it.
struct SourcePrimvar {
  // Its name without the `primvars:` namespace ("st", "displayColor").
  pxr::TfToken name;
  // Its interpolation, which RateOf maps to a rate.
  pxr::HdInterpolation interpolation = pxr::HdInterpolationConstant;
  // A scalar, vector or matrix, or an array of them; any other type is
  // dropped.
  pxr::VtValue value;
  // The index of the value of each element, or none when it is not indexed.
  pxr::VtIntArray indices;
  // The number of values that make up each element: several per point,
  // face or face-vertex. Only 1 is taken; larger ones are dropped.
  int element_size = 1;
};

// The numbers of a primvar's value, `components` per element.
struct Values {
  // count × components numbers, element after element: int32 for integer
  // primvars, float for every other.
  host::Numbers numbers;
  // 1 for a scalar, 2 to 4 for a vector, 16 for a 4 × 4 matrix.
  std::uint32_t components = 1;
  // The elements: 1 for a value that is not an array.
  std::size_t count = 0;
};

// A primvar of a mesh, classified: its rate and its values.
struct Classified {
  // From its interpolation.
  host::PrimvarRate rate = host::PrimvarRate::kConstant;
  // Its numbers, indices not yet applied.
  Values values;
};

// `indices` as unsigned, each checked below `count`; fails naming `what`
// and the first index out of range.
[[nodiscard]] std::expected<std::vector<std::uint32_t>, std::string>
CheckedIndices(const pxr::VtIntArray& indices, std::size_t count,
               std::string_view what);

// The values of a primvar at a rate other than per corner, with its
// indices applied: exactly the elements it needs, or at least one for a
// constant one.
[[nodiscard]] std::expected<Values, std::string> Elements(
    Values values, const SourcePrimvar& source, host::PrimvarRate rate,
    std::size_t needed);

// The value of each face-vertex of a face-varying primvar of `values`:
// its indices, checked, or each face-vertex its own when it is not
// indexed. Fails unless there is one per face-vertex.
[[nodiscard]] std::expected<std::vector<std::uint32_t>, std::string>
FaceVertexValues(const Values& values, const SourcePrimvar& source,
                 std::size_t face_vertices);

// The rate and the values of `source`, a primvar of the mesh at `path`;
// none, with a debug message, for one a mesh does not take: of an element
// size above 1, an interpolation it has no rate for, or values that are
// not numeric.
[[nodiscard]] std::optional<Classified> Classify(const SourcePrimvar& source,
                                                 std::string_view path);

// Whether a primvar is in the skel: namespace: an input to skinning the
// points, not data for the materials.
[[nodiscard]] bool IsSkinningInput(const SourcePrimvar& primvar);

// How ReadPrimvars gives an indexed primvar. A mesh keeps the indices,
// which make face-varying seams; an instancer flattens them.
enum class PrimvarIndices : std::uint8_t {
  // Its values, and its indices.
  kKept,
  // Its values flattened through its indices, as Hydra's Get gives them.
  kFlattened,
};

// The primvars of the prim at `prim_id` of each of `interpolations`, in
// their order, indexed ones as `indices` says, at the frame. Their values
// are read as they are; nothing is checked here.
[[nodiscard]] std::vector<SourcePrimvar> ReadPrimvars(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    std::span<const pxr::HdInterpolation> interpolations,
    PrimvarIndices indices);

// The elements of the value of `source`, a primvar of the prim at `path`
// whose value is a numeric value or array, as a constant primvar holding
// them all, one after another; none, with a debug message, for a value of
// another type.
[[nodiscard]] std::optional<host::Primvar> ConstantPrimvar(
    const SourcePrimvar& source, std::string_view path);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
