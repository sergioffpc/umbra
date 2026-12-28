// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render delegate reads a primvar into numbers. A primvar is a named
// value that a mesh carries over its surface, such as a color per point.
// include/umbra/render/frontend/delegate/mesh.h explains the kinds.
//
// Hydra gives a primvar as a name, a value of one of many types, and an
// interpolation. It may also give indices. A device takes a flat list of
// numbers and a rate, which says what each number belongs to. The reading takes
// three steps:
//
// 1. The value's type becomes numbers and a count of components. Two GfVec3f
//    become six floats, three to an element.
// 2. The interpolation becomes the rate.
// 3. The indices, when there are some, pick the value of each element. With the
//    values red and blue and the indices 0, 1, 1, the three elements are red,
//    blue and blue.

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
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity_format.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// Is the tag of a primvar's elements: the faces, points or face-vertices
// that each take a value, or the one element of a constant primvar.
struct Element {
  using Rep = std::uint64_t;
};

// How many elements a primvar has, or needs.
using ElementCount = base::quantity::Count<Element>;

// A primvar of a mesh or an instancer, as Hydra gives it.
struct SourcePrimvar {
  // The name without the `primvars:` namespace ("st", "displayColor").
  pxr::TfToken name;
  // The interpolation, which RateOf maps to a rate.
  pxr::HdInterpolation interpolation = pxr::HdInterpolationConstant;
  // A scalar, vector or matrix, or an array of them. Any other type is
  // dropped.
  pxr::VtValue value;
  // The index of the value of each element. Empty when the primvar is not
  // indexed.
  pxr::VtIntArray indices;
  // The number of values that make up each element, which may be several
  // per point, face or face-vertex. Only 1 is taken. A primvar with a larger
  // size is dropped. It is Hydra's own number, read as Hydra gives it.
  // NOLINTNEXTLINE(custom-umbra-unit-field): Hydra's elementSize, an int.
  int element_size = 1;
};

// The numbers of a primvar's value, `components` per element.
struct Values {
  // count × components numbers, element after element. They are int32 for
  // integer primvars, and float for every other.
  scene::Numbers numbers;
  // 1 for a scalar, 2 to 4 for a vector, 16 for a 4 × 4 matrix.
  contract::prim::ComponentCount components{1};
  // The count of elements. It is 1 for a value that is not an array.
  ElementCount count;
};

// A primvar of a mesh, classified: its rate and its values.
struct Classified {
  // The rate, from the interpolation.
  scene::PrimvarRate rate = scene::PrimvarRate::kConstant;
  // The numbers, with the indices not yet applied.
  Values values;
};

// `indices` as unsigned, each checked below `count`, the things they index.
// On failure, the error names `what` and the first index out of range.
template <base::quantity::Numbered Tag>
[[nodiscard]] std::expected<std::vector<std::uint32_t>, std::string>
CheckedIndices(const pxr::VtIntArray& indices, base::quantity::Count<Tag> count,
               std::string_view what) {
  std::vector<std::uint32_t> checked;
  checked.reserve(indices.size());
  for (const int index : indices) {
    if (std::cmp_less(index, 0) ||
        std::cmp_greater_equal(index, count.Value())) {
      return std::unexpected(
          std::format("{}: index {} out of range, of {}", what, index, count));
    }
    checked.push_back(static_cast<std::uint32_t>(index));
  }
  return checked;
}

// The values of a primvar at a rate other than per corner, with its indices
// applied. It needs exactly `needed` elements. A constant primvar needs at
// least `needed`.
[[nodiscard]] std::expected<Values, std::string> Elements(
    Values values, const SourcePrimvar& source, scene::PrimvarRate rate,
    ElementCount needed);

// The index of the value of each face-vertex of a face-varying primvar. An
// indexed primvar gives its checked indices. Otherwise each face-vertex has
// its own value. It fails unless there is one per face-vertex.
[[nodiscard]] std::expected<std::vector<std::uint32_t>, std::string>
FaceVertexValues(const Values& values, const SourcePrimvar& source,
                 ElementCount face_vertices);

// The rate and the values of `source`, a primvar of the mesh at `path`. A
// mesh does not take a primvar in three cases, which give none and a debug
// message:
// - an element size above 1;
// - an interpolation with no rate;
// - values that are not numeric.
[[nodiscard]] std::optional<Classified> Classify(const SourcePrimvar& source,
                                                 std::string_view path);

// Whether a primvar is in the skel: namespace. Such a primvar is an input
// to skinning the points, not data for the materials.
[[nodiscard]] bool IsSkinningInput(const SourcePrimvar& primvar);

// How ReadPrimvars gives an indexed primvar. A mesh keeps the indices,
// which make face-varying seams. An instancer flattens them.
enum class PrimvarIndices : std::uint8_t {
  // The values, and the indices apart.
  kKept,
  // The values flattened through the indices, as Hydra's Get gives them.
  kFlattened,
};

// The primvars of the prim at `prim_id` of each of `interpolations`, in
// that order, at the frame. Indexed primvars come as `indices` says. The
// values are read as they are, and nothing is checked here.
[[nodiscard]] std::vector<SourcePrimvar> ReadPrimvars(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    std::span<const pxr::HdInterpolation> interpolations,
    PrimvarIndices indices);

// The elements of `source`, a primvar of the prim at `path`, as a constant
// primvar that holds them all, one after another. The value is a numeric
// value or array. A value of another type gives none, with a debug message.
[[nodiscard]] std::optional<scene::Primvar> ConstantPrimvar(
    const SourcePrimvar& source, std::string_view path);

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
