// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a primvar that Hydra gives becomes the numbers a host copy holds. The
// render delegate reads the values by type, takes the rate from the
// interpolation, and resolves the indices into elements. See
// include/umbra/render/frontend/delegate/primvar.h.

#include "umbra/render/frontend/delegate/primvar.h"

#include <pxr/base/gf/half.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/traits.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec2h.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/gf/vec4h.h>
#include <pxr/base/gf/vec4i.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/enums.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/usd/sdf/path.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/diagnostic/log.h"
#include "umbra/render/frontend/delegate/gf.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::delegate {
namespace {

using scene::HostBuffer;
using scene::Numbers;

// The scalar type of a primvar element, which is the type of its
// components. A scalar is its own scalar type.
template <typename T>
struct ScalarOf {
  using Type = T;
};
// A Gf vector's scalar type is its ScalarType.
template <typename T>
  requires pxr::GfIsGfVec<T>::value
struct ScalarOf<T> {
  using Type = T::ScalarType;
};
// GfMatrix4d's scalar type is double.
template <>
struct ScalarOf<pxr::GfMatrix4d> {
  using Type = double;
};

// The count of components of a primvar element. It is the dimension for a
// Gf vector, 16 for a 4 × 4 matrix, and 1 for a scalar.
template <typename T>
constexpr std::uint32_t ComponentsOf() {
  if constexpr (pxr::GfIsGfVec<T>::value) {
    return static_cast<std::uint32_t>(T::dimension);
  } else if constexpr (std::is_same_v<T, pxr::GfMatrix4d>) {
    return 16;
  } else {
    return 1;
  }
}

// The numbers a host copy holds an element of type T in: integers for
// integers, and floats otherwise.
template <typename T>
using NumbersOf =
    std::conditional_t<std::is_same_v<typename ScalarOf<T>::Type, int>,
                       HostBuffer<std::int32_t>, HostBuffer<float>>;

// Appends the components of `element` to `out`, converted to its numbers.
// Double narrows to float, and half widens to float.
template <typename T>
void Append(const T& element, NumbersOf<T>& out) {
  using Number = NumbersOf<T>::value_type;
  if constexpr (ComponentsOf<T>() > 1) {
    const auto components = Components<Number, ComponentsOf<T>()>(element);
    out.insert(out.end(), components.begin(), components.end());
  } else {
    out.push_back(static_cast<Number>(element));
  }
}

// The values of `value` when it holds a T or an array of T. None
// otherwise.
template <typename T>
std::optional<Values> ValuesAs(const pxr::VtValue& value) {
  NumbersOf<T> numbers;
  std::size_t count = 0;
  if (value.IsHolding<pxr::VtArray<T>>()) {
    const auto& array = value.UncheckedGet<pxr::VtArray<T>>();
    numbers.reserve(array.size() * ComponentsOf<T>());
    for (const T& element : array) {
      Append(element, numbers);
    }
    count = array.size();
  } else if (value.IsHolding<T>()) {
    Append(value.UncheckedGet<T>(), numbers);
    count = 1;
  } else {
    return std::nullopt;
  }
  return Values{
      .numbers = std::move(numbers),
      .components = ComponentsOf<T>(),
      .count = count,
  };
}

// The values of the first of Ts that `value` holds, alone or as an array.
// None when it holds none of them.
template <typename... Ts>
std::optional<Values> ValuesAsAny(const pxr::VtValue& value) {
  std::optional<Values> values;
  static_cast<void>(
      ((values = ValuesAs<Ts>(value), values.has_value()) || ...));
  return values;
}

// The values of a numeric primvar, or none for another type. The numeric
// types are the scalar, vector and 4 × 4 matrix types of float, double, half
// and int that USD primvars take. Strings, tokens, bools and asset paths are
// not numbers.
std::optional<Values> NumericValues(const pxr::VtValue& value) {
  return ValuesAsAny<float, double, pxr::GfHalf, int, pxr::GfVec2f,
                     pxr::GfVec3f, pxr::GfVec4f, pxr::GfVec2d, pxr::GfVec3d,
                     pxr::GfVec4d, pxr::GfVec2h, pxr::GfVec3h, pxr::GfVec4h,
                     pxr::GfVec2i, pxr::GfVec3i, pxr::GfVec4i, pxr::GfMatrix4d>(
      value);
}

// The numbers of the elements of `numbers` at `indices`, in their order,
// `components` numbers each. The result is an indexed primvar flattened.
// The caller has already checked `indices` against the elements.
template <typename Number>
HostBuffer<Number> GatherNumbers(std::span<const Number> numbers,
                                 std::size_t components,
                                 std::span<const std::uint32_t> indices) {
  HostBuffer<Number> gathered;
  gathered.reserve(indices.size() * components);
  for (const std::uint32_t index : indices) {
    const std::span<const Number> element = numbers.subspan(
        static_cast<std::size_t>(index) * components, components);
    gathered.insert(gathered.end(), element.begin(), element.end());
  }
  return gathered;
}

// The numbers of the elements at `indices`, in their order, for either kind
// of numbers `values` holds.
Numbers Gather(const Values& values, std::span<const std::uint32_t> indices) {
  return std::visit(
      [&](const auto& numbers) -> Numbers {
        return GatherNumbers(std::span(numbers), values.components, indices);
      },
      values.numbers);
}

// The rate of an interpolation. None for an interpolation a mesh does not
// take: instance, which only an instancer has. Vertex and varying are the
// same on triangles, since both interpolate barycentrically from the
// points.
std::optional<scene::PrimvarRate> RateOf(pxr::HdInterpolation interpolation) {
  switch (interpolation) {
    case pxr::HdInterpolationConstant:
      return scene::PrimvarRate::kConstant;
    case pxr::HdInterpolationUniform:
      return scene::PrimvarRate::kPerFace;
    case pxr::HdInterpolationVertex:
    case pxr::HdInterpolationVarying:
      return scene::PrimvarRate::kPerVertex;
    case pxr::HdInterpolationFaceVarying:
      return scene::PrimvarRate::kPerCorner;
    default:
      return std::nullopt;
  }
}

// The message for a primvar whose count does not match its rate, such as
// "primvar st has 3 values, 8 needed".
std::string WrongCount(const SourcePrimvar& source, std::size_t given,
                       std::size_t needed) {
  return std::format("primvar {} has {} values, {} needed",
                     source.name.GetString(), given, needed);
}

// Logs "{path}: primvar {name} of type {type} not supported; dropped" for
// `source`, a primvar of the prim at `path` that umbra does not take.
void LogDropped(const SourcePrimvar& source, std::string_view path) {
  UMBRA_LOG_DEBUG(kUsd, "{}: primvar {} of type {} not supported; dropped",
                  path, source.name.GetString(), source.value.GetTypeName());
}

// The values of `source`, a primvar of the prim at `path`. Values that are
// not numeric give none, with a debug message.
std::optional<Values> NumericValuesOf(const SourcePrimvar& source,
                                      std::string_view path) {
  std::optional<Values> values = NumericValues(source.value);
  if (!values.has_value()) {
    LogDropped(source, path);
  }
  return values;
}

}  // namespace

std::expected<std::vector<std::uint32_t>, std::string> CheckedIndices(
    const pxr::VtIntArray& indices, std::size_t count, std::string_view what) {
  std::vector<std::uint32_t> checked;
  checked.reserve(indices.size());
  for (const int index : indices) {
    if (std::cmp_less(index, 0) || std::cmp_greater_equal(index, count)) {
      return std::unexpected(
          std::format("{}: index {} out of range, of {}", what, index, count));
    }
    checked.push_back(static_cast<std::uint32_t>(index));
  }
  return checked;
}

std::expected<Values, std::string> Elements(Values values,
                                            const SourcePrimvar& source,
                                            scene::PrimvarRate rate,
                                            std::size_t needed) {
  const std::string what = std::format("primvar {}", source.name.GetString());
  if (!source.indices.empty()) {
    const auto indices = CheckedIndices(source.indices, values.count, what);
    if (!indices.has_value()) {
      return std::unexpected(indices.error());
    }
    values.numbers = Gather(values, *indices);
    values.count = indices->size();
  }
  const bool matches = rate == scene::PrimvarRate::kConstant
                           ? values.count >= needed
                           : values.count == needed;
  if (!matches) {
    return std::unexpected(WrongCount(source, values.count, needed));
  }
  return values;
}

std::expected<std::vector<std::uint32_t>, std::string> FaceVertexValues(
    const Values& values, const SourcePrimvar& source,
    std::size_t face_vertices) {
  const std::size_t given =
      source.indices.empty() ? values.count : source.indices.size();
  if (given != face_vertices) {
    return std::unexpected(WrongCount(source, given, face_vertices));
  }
  if (!source.indices.empty()) {
    return CheckedIndices(source.indices, values.count,
                          std::format("primvar {}", source.name.GetString()));
  }
  std::vector<std::uint32_t> indices(face_vertices);
  std::ranges::iota(indices, 0U);
  return indices;
}

std::optional<Classified> Classify(const SourcePrimvar& source,
                                   std::string_view path) {
  if (source.element_size > 1) {
    UMBRA_LOG_DEBUG(kUsd,
                    "{}: primvar {} of element size {} not supported; "
                    "dropped",
                    path, source.name.GetString(), source.element_size);
    return std::nullopt;
  }
  const std::optional<scene::PrimvarRate> rate = RateOf(source.interpolation);
  if (!rate.has_value()) {
    LogDropped(source, path);
    return std::nullopt;
  }
  std::optional<Values> values = NumericValuesOf(source, path);
  if (!values.has_value()) {
    return std::nullopt;
  }
  return Classified{.rate = *rate, .values = std::move(*values)};
}

bool IsSkinningInput(const SourcePrimvar& primvar) {
  return primvar.name.GetString().starts_with("skel:");
}

std::vector<SourcePrimvar> ReadPrimvars(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    std::span<const pxr::HdInterpolation> interpolations,
    PrimvarIndices indices) {
  std::vector<SourcePrimvar> primvars;
  for (const pxr::HdInterpolation interpolation : interpolations) {
    for (const pxr::HdPrimvarDescriptor& descriptor :
         delegate.GetPrimvarDescriptors(prim_id, interpolation)) {
      SourcePrimvar primvar{
          .name = descriptor.name,
          .interpolation = interpolation,
          .value = {},
          .indices = {},
          .element_size = descriptor.elementSize,
      };
      // Get flattens an indexed primvar. GetIndexedPrimvar keeps its
      // indices apart.
      primvar.value = descriptor.indexed && indices == PrimvarIndices::kKept
                          ? delegate.GetIndexedPrimvar(prim_id, descriptor.name,
                                                       &primvar.indices)
                          : delegate.Get(prim_id, descriptor.name);
      primvars.push_back(std::move(primvar));
    }
  }
  return primvars;
}

std::optional<scene::Primvar> ConstantPrimvar(const SourcePrimvar& source,
                                              std::string_view path) {
  std::optional<Values> values = NumericValuesOf(source, path);
  if (!values.has_value()) {
    return std::nullopt;
  }
  return scene::Primvar{
      .name = source.name.GetString(),
      .rate = scene::PrimvarRate::kConstant,
      .components = values->components,
      .values = std::move(values->numbers),
      .indices = {},
  };
}

}  // namespace umbra::render::frontend::delegate
