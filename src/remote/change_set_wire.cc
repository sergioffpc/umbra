// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a change set is written to and read from a payload; the layout is in
// src/remote/change_set_wire.h.
//
// 1. Writing walks the ChangeSet's members in order, and each prim's fields
//    in the order of its struct, putting numbers and strings into the
//    writer's chunks and viewing arrays of numbers in place. A struct is
//    put member by member, an std::array element by element, so its bytes
//    on the wire are its numbers whatever its layout.
// 2. The arrays of points, triangles and matrices are viewed in place as
//    their bytes: a static_assert of each type checks that its bytes are
//    its numbers one after another with no padding, so a build whose
//    layout differs does not compile rather than send other bytes.
// 3. Reading walks the same order. Each array and string is copied into an
//    array of the result's storage, and each struct of views is rebuilt
//    over those arrays, then kept there too, so the views of the result
//    point into nothing else. Every struct is read member by member and
//    built from its members, points, triangles and matrices included.
// 4. Read apart, the reader moves to a storage of each prim's own before it
//    reads a prim added or updated whole, and back after; the prim, kept
//    there as the one prim its own change set adds, leaves the list of
//    its kind empty.
// 5. Every enum is checked against its last enumerator and every variant's
//    index against its alternatives; a payload that fails a check, or a
//    read, or holds bytes after the change set, is refused whole.

#include "change_set_wire.h"

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"
#include "wire.h"

namespace umbra::remote::internal {

namespace {

using device::ChangeFlags;
using device::Float3;
using device::Light;
using device::MaterialNetwork;
using device::ParameterValue;
using device::Primvar;
using device::Prototype;

// The change flags, in the order of their bits on the wire: bit i of the
// byte written is kFlags[i].
constexpr std::array<ChangeFlags, 6> kFlags = {
    ChangeFlags::kPlacement, ChangeFlags::kPoints,    ChangeFlags::kTopology,
    ChangeFlags::kPrimvars,  ChangeFlags::kMaterials, ChangeFlags::kEmission,
};

// --- The arrays that cross where they lie --------------------------------

// A point: its value's x, y and z, then its padding, four floats
// (include/umbra/device/render_data.h checks Float3's side of it).
static_assert(std::is_standard_layout_v<Imath::V3f> &&
              sizeof(Imath::V3f) == 3 * sizeof(float) &&
              offsetof(Imath::V3f, x) == 0 &&
              offsetof(Imath::V3f, y) == sizeof(float) &&
              offsetof(Imath::V3f, z) == 2 * sizeof(float));
// A triangle: its corners' three indices.
static_assert(std::is_standard_layout_v<device::Triangle> &&
              sizeof(device::Triangle) == 3 * sizeof(std::uint32_t));
// A matrix: its sixteen doubles, row by row.
static_assert(std::is_standard_layout_v<Imath::M44d> &&
              sizeof(Imath::M44d) == 16 * sizeof(double) &&
              offsetof(Imath::M44d, x) == 0);

// --- Writing -------------------------------------------------------------

// Writes `values`, one after another, with no count: the elements of an
// std::array, whose size both ends know.
template <WireNumber T, std::size_t N>
void PutEach(WireWriter& out, const std::array<T, N>& values) {
  for (const T value : values) {
    out.Put(value);
  }
}

// Writes `items`, structs the asserts above check: their count, then their
// bytes, viewed in place when they are many.
template <typename T>
  requires std::same_as<T, Float3> || std::same_as<T, device::Triangle> ||
           std::same_as<T, Imath::M44d>
void PutInPlace(WireWriter& out,
                std::span<const T> items UMBRA_LIFETIME_CAPTURE_BY(out)) {
  out.Put<std::uint64_t>(items.size());
  out.PutBytes(std::as_bytes(items));
}

// Writes `color`: its red, green and blue.
void PutColor(WireWriter& out, const device::Color& color) {
  PutEach(out, color.rgb);
}

// Writes `color`: its red, green and blue, then its alpha.
void PutColorAlpha(WireWriter& out, const device::ColorAlpha& color) {
  PutEach(out, color.rgb);
  out.Put(color.alpha);
}

// Writes `ids`: one count per kind, in the order of ChangeSet's members.
void PutIdCounts(WireWriter& out, const device::IdCounts& ids) {
  out.Put(ids.prototypes);
  out.Put(ids.lights);
  out.Put(ids.materials);
  out.Put(ids.cameras);
  out.Put(ids.textures);
}

// Writes `value`, if any: a byte, 1 when the value follows.
template <WireNumber T>
void PutOptional(WireWriter& out, const std::optional<T>& value) {
  out.Put<std::uint8_t>(value.has_value() ? 1 : 0);
  if (value.has_value()) {
    out.Put(*value);
  }
}

// Writes `items`, their count then each by `write`.
template <typename T, typename Write>
void PutList(WireWriter& out, std::span<const T> items, const Write& write) {
  out.Put<std::uint64_t>(items.size());
  for (const T& item : items) {
    write(out, item);
  }
}

// Writes `texts`, their count then each string.
void PutStrings(WireWriter& out, std::span<const std::string_view> texts) {
  out.Put<std::uint64_t>(texts.size());
  for (const std::string_view text : texts) {
    out.PutString(text);
  }
}

void PutPrimvar(WireWriter& out, const Primvar& primvar) {
  out.PutString(primvar.name);
  out.Put(primvar.rate);
  out.Put(primvar.components);
  out.PutArray(primvar.floats);
  out.PutArray(primvar.integers);
  out.PutArray(primvar.indices);
}

void PutInstance(WireWriter& out, const device::Instance& instance) {
  PutInPlace(out, instance.object_to_world);
  PutList(out, instance.primvars, PutPrimvar);
}

void PutEmission(WireWriter& out, const device::Emission& emission) {
  out.Put(emission.intensity);
  out.Put(emission.exposure);
  out.Put(emission.normalization);
  PutColor(out, emission.color);
  PutOptional(out, emission.color_temperature);
}

void PutPrototype(WireWriter& out, const Prototype& prototype) {
  out.Put(prototype.id);
  out.PutString(prototype.path);
  PutList(out, prototype.points,
          [](WireWriter& writer, std::span<const Float3> points) {
            PutInPlace(writer, points);
          });
  PutInPlace(out, prototype.triangles);
  out.PutArray(prototype.source_faces);
  out.PutArray(prototype.face_vertex_counts);
  PutPrimvar(out, prototype.normals);
  PutList(out, prototype.primvars, PutPrimvar);
  out.Put(prototype.sidedness);
  out.PutArray(prototype.materials);
  out.PutArray(prototype.triangle_materials);
  PutList(out, prototype.instances, PutInstance);
  out.Put<std::uint8_t>(prototype.emission.has_value() ? 1 : 0);
  if (prototype.emission.has_value()) {
    PutEmission(out, *prototype.emission);
  }
}

void PutUpdated(WireWriter& out, const device::UpdatedPrototype& updated) {
  PutPrototype(out, updated.prototype);
  std::uint8_t bits = 0;
  for (std::size_t bit = 0; bit < kFlags.size(); ++bit) {
    if (HasAny(updated.changes, kFlags.at(bit))) {
      bits = static_cast<std::uint8_t>(bits | (1U << bit));
    }
  }
  out.Put(bits);
}

// Writes the alternative `shape` holds, after its index.
void PutShape(WireWriter& out, const Light::Shape& shape) {
  out.Put(static_cast<std::uint8_t>(shape.index()));
  std::visit(
      [&out](const auto& alternative) {
        using Alternative = std::remove_cvref_t<decltype(alternative)>;
        if constexpr (std::is_same_v<Alternative, Light::Sphere> ||
                      std::is_same_v<Alternative, Light::Disk>) {
          out.Put(alternative.radius);
        } else if constexpr (std::is_same_v<Alternative, Light::Rect>) {
          out.Put(alternative.width);
          out.Put(alternative.height);
          PutOptional(out, alternative.texture);
        } else if constexpr (std::is_same_v<Alternative, Light::Cylinder>) {
          out.Put(alternative.length);
          out.Put(alternative.radius);
        } else if constexpr (std::is_same_v<Alternative, Light::Distant>) {
          out.Put(alternative.angle);
        } else if constexpr (std::is_same_v<Alternative, Light::Dome>) {
          PutOptional(out, alternative.texture);
          out.Put(alternative.format);
          // One matrix, as an array of one, so that the reader checks it is
          // there.
          PutInPlace(out, std::span(&alternative.orientation, 1));
          out.PutArray(alternative.portals);
        } else {
          static_assert(std::is_same_v<Alternative, Light::Portal>);
          out.Put(alternative.width);
          out.Put(alternative.height);
        }
      },
      shape);
}

void PutIes(WireWriter& out, const device::IesProfile& profile) {
  out.PutArray(profile.vertical_angles);
  out.PutArray(profile.horizontal_angles);
  out.PutArray(profile.candelas);
  out.Put(profile.power);
  out.Put(profile.normalization);
}

void PutLight(WireWriter& out, const Light& light) {
  out.Put(light.id);
  out.PutString(light.path);
  PutShape(out, light.shape);
  out.Put(light.intensity);
  out.Put(light.exposure);
  out.Put(light.normalization);
  PutColor(out, light.color);
  PutOptional(out, light.color_temperature);
  out.Put(light.cone_angle);
  out.Put<std::uint8_t>(light.ies_profile.has_value() ? 1 : 0);
  if (light.ies_profile.has_value()) {
    PutIes(out, *light.ies_profile);
  }
  PutList(out, light.instances, PutInstance);
  out.PutArray(light.tilt_factors);
}

// Writes the value `value` holds, after its index.
void PutValue(WireWriter& out, const ParameterValue& value) {
  out.Put(static_cast<std::uint8_t>(value.index()));
  std::visit(
      [&out](const auto& held) {
        using Held = std::remove_cvref_t<decltype(held)>;
        if constexpr (std::is_same_v<Held, bool>) {
          out.Put<std::uint8_t>(held ? 1 : 0);
        } else if constexpr (std::is_same_v<Held, std::string_view>) {
          out.PutString(held);
        } else if constexpr (std::is_same_v<
                                 Held, std::span<const std::string_view>>) {
          PutStrings(out, held);
        } else if constexpr (std::is_same_v<Held,
                                            std::span<const std::int32_t>> ||
                             std::is_same_v<Held, std::span<const float>>) {
          out.PutArray(held);
        } else if constexpr (std::is_same_v<Held, device::Color>) {
          PutColor(out, held);
        } else if constexpr (std::is_same_v<Held, device::ColorAlpha>) {
          PutColorAlpha(out, held);
        } else if constexpr (WireNumber<Held>) {
          // An int, a float or a texture's id.
          out.Put(held);
        } else {
          // A vector, a point or a matrix: an std::array of floats.
          PutEach(out, held);
        }
      },
      value);
}

void PutNode(WireWriter& out, const device::MaterialNode& node) {
  out.PutString(node.name);
  out.Put(node.kind);
  out.PutString(node.shader);
  PutList(out, node.parameters,
          [](WireWriter& writer, const device::Parameter& parameter) {
            writer.PutString(parameter.name);
            PutValue(writer, parameter.value);
          });
  PutList(out, node.connections,
          [](WireWriter& writer, const device::Connection& connection) {
            writer.PutString(connection.input);
            writer.Put(connection.node);
            writer.PutString(connection.output);
          });
}

void PutMaterial(WireWriter& out, const MaterialNetwork& material) {
  out.Put(material.id);
  out.PutString(material.path);
  PutList(out, material.nodes, PutNode);
  out.Put(material.surface.node);
  out.PutString(material.surface.name);
}

void PutCamera(WireWriter& out, const device::Camera& camera) {
  out.Put(camera.id);
  out.PutString(camera.path);
  out.Put(camera.projection);
  PutInPlace(out, camera.camera_to_world);
  out.Put(camera.focal_length);
  PutEach(out, camera.aperture);
  PutEach(out, camera.aperture_offset);
  PutEach(out, camera.clipping_range);
  out.Put(camera.f_stop);
  out.Put(camera.focus_distance);
  out.Put(camera.exposure_scale);
}

void PutTexture(WireWriter& out, const device::Texture& texture) {
  out.Put(texture.id);
  out.PutString(texture.file);
  out.PutString(texture.color_space);
}

// Writes the changes of one kind: those added and updated by `write`, then
// the ids removed.
template <typename View, typename Id, typename Write>
void PutChanges(WireWriter& out, const device::Changes<View, Id>& changes,
                const Write& write) {
  PutList(out, changes.added, write);
  PutList(out, changes.updated, write);
  out.PutArray(changes.removed);
}

// --- Reading -------------------------------------------------------------

// The alternatives of ParameterValue, by index: see its declaration.
enum class ValueIndex : std::uint8_t {
  kBool = 0,
  kInt = 1,
  kFloat = 2,
  kFloat2 = 3,
  kFloat3 = 4,
  kFloat4 = 5,
  kFloat9 = 6,
  kFloat16 = 7,
  kColor = 8,
  kColorAlpha = 9,
  kString = 10,
  kTexture = 11,
  kInts = 12,
  kFloats = 13,
  kStrings = 14,
};
static_assert(std::variant_size_v<ParameterValue> ==
              std::to_underlying(ValueIndex::kStrings) + 1);

// Reads the fields of a change set into views of a storage.
class ChangeSetReader {
 public:
  // Each prim read apart: its storage and the change set that adds it
  // alone, which views that storage.
  using Apart = std::vector<std::pair<Storage, device::ChangeSet>>;

  // Reads `payload`, keeping what it reads in `storage`, or, when `apart`
  // is given, each prim added or updated whole in `apart`; all outlive it.
  ChangeSetReader(
      std::span<const std::byte> payload UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Storage& storage UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Apart* UMBRA_NULLABLE apart UMBRA_LIFETIME_CAPTURE_BY_THIS = nullptr)
      : in_(payload), storage_(&storage), apart_(apart) {}

  // The change set; read once.
  [[nodiscard]] device::ChangeSet Read();

  // Whether the payload held exactly a valid change set.
  [[nodiscard]] bool HasSucceeded() const {
    return !in_.HasFailed() && in_.rest().empty();
  }

 private:
  // The next string, kept.
  std::string_view String() { return storage_->Keep(in_.GetString()); }

  // The next array of T, kept.
  template <typename T>
  std::span<const T> Array() {
    return storage_->KeepArray(in_.GetArray<T>());
  }

  // The next list, each item read by `read`, kept.
  template <typename T, typename Read>
  std::span<const T> List(const Read& read) {
    const std::uint64_t count = in_.GetCount(1);
    std::vector<T> items;
    items.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t index = 0; index < count && !in_.HasFailed(); ++index) {
      items.push_back(read());
    }
    return storage_->KeepArray(std::move(items));
  }

  // The next list of prims of the kind `kKind` holds, added or updated
  // whole, each read by `read`: kept as List keeps it, or, when the reader
  // reads apart, each into apart_, leaving the list empty.
  template <auto kKind, typename Read>
  std::span<const PrimOf<kKind>> Prims(const Read& read) {
    if (apart_ == nullptr) {
      return List<PrimOf<kKind>>(read);
    }
    const std::uint64_t count = in_.GetCount(1);
    Storage* const whole = storage_;
    for (std::uint64_t index = 0; index < count && !in_.HasFailed(); ++index) {
      auto& [storage, alone] = apart_->emplace_back();
      storage_ = &storage;
      (alone.*kKind).added = storage.KeepArray(std::vector{read()});
    }
    storage_ = whole;
    return {};
  }

  // The next `N` values of T, as PutEach wrote them.
  template <WireNumber T, std::size_t N>
  std::array<T, N> Each() {
    std::array<T, N> values{};
    for (T& value : values) {
      value = in_.Get<T>();
    }
    return values;
  }

  // The next optional value of T.
  template <WireNumber T>
  std::optional<T> Optional() {
    if (in_.Get<std::uint8_t>() == 0) {
      return std::nullopt;
    }
    return in_.Get<T>();
  }

  // Whether the next byte says a value follows; fails on a byte above 1.
  bool HasNext() {
    const auto flag = in_.Get<std::uint8_t>();
    if (flag > 1) {
      in_.Fail();
    }
    return flag == 1;
  }

  // The next color, as PutColor wrote it.
  device::Color ReadColor();
  // The next color with an alpha, as PutColorAlpha wrote it.
  device::ColorAlpha ReadColorAlpha();
  // The next id counts, as PutIdCounts wrote them.
  device::IdCounts ReadIdCounts();
  // The next array of points, each read as its four floats and kept.
  std::span<const Float3> Points();
  // The next array of triangles, each read as its three indices and kept.
  std::span<const device::Triangle> Triangles();
  // The next array of matrices, each read as its sixteen doubles and kept.
  std::span<const Imath::M44d> Matrices();
  Primvar ReadPrimvar();
  device::Instance ReadInstance();
  device::Emission ReadEmission();
  Prototype ReadPrototype();
  device::UpdatedPrototype ReadUpdated();
  Light::Shape ReadShape();
  Light::Dome ReadDome();
  device::IesProfile ReadIes();
  Light ReadLight();
  ParameterValue ReadValue();
  ParameterValue ReadSpanValue(ValueIndex index);
  device::MaterialNode ReadNode();
  MaterialNetwork ReadMaterial();
  device::Camera ReadCamera();
  device::Texture ReadTexture();
  device::PrototypeChanges ReadPrototypes();

  // The changes of the kind `kKind` holds, each prim read by `read`.
  template <auto kKind, typename Read>
  auto ReadChanges(const Read& read) {
    std::remove_cvref_t<decltype(std::declval<device::ChangeSet>().*kKind)>
        changes;
    changes.added = Prims<kKind>(read);
    changes.updated = Prims<kKind>(read);
    changes.removed = Array<typename decltype(changes.removed)::value_type>();
    return changes;
  }

  // The payload.
  WireReader in_;
  // Where what is read is kept; never null.
  Storage* storage_;
  // Where each prim added or updated whole is read apart, when it is.
  Apart* UMBRA_NULLABLE apart_;
};

device::Color ChangeSetReader::ReadColor() { return {.rgb = Each<float, 3>()}; }

device::ColorAlpha ChangeSetReader::ReadColorAlpha() {
  return {
      .rgb = Each<float, 3>(),
      .alpha = in_.Get<float>(),
  };
}

device::IdCounts ChangeSetReader::ReadIdCounts() {
  device::IdCounts ids;
  ids.prototypes = in_.Get<std::uint32_t>();
  ids.lights = in_.Get<std::uint32_t>();
  ids.materials = in_.Get<std::uint32_t>();
  ids.cameras = in_.Get<std::uint32_t>();
  ids.textures = in_.Get<std::uint32_t>();
  return ids;
}

std::span<const Float3> ChangeSetReader::Points() {
  const std::uint64_t count = in_.GetCount(sizeof(Float3));
  std::vector<Float3> points;
  points.reserve(static_cast<std::size_t>(count));
  for (std::uint64_t index = 0; index < count; ++index) {
    // Its value, then its padding, which is read and left 0.
    const auto floats = Each<float, 4>();
    points.push_back({
        .value = Imath::V3f(floats.at(0), floats.at(1), floats.at(2)),
        .padding = 0.0F,
    });
  }
  return storage_->KeepArray(std::move(points));
}

std::span<const device::Triangle> ChangeSetReader::Triangles() {
  const std::uint64_t count = in_.GetCount(sizeof(device::Triangle));
  std::vector<device::Triangle> triangles;
  triangles.reserve(static_cast<std::size_t>(count));
  for (std::uint64_t index = 0; index < count; ++index) {
    triangles.push_back(Each<std::uint32_t, 3>());
  }
  return storage_->KeepArray(std::move(triangles));
}

std::span<const Imath::M44d> ChangeSetReader::Matrices() {
  const std::uint64_t count = in_.GetCount(sizeof(Imath::M44d));
  std::vector<Imath::M44d> matrices;
  matrices.reserve(static_cast<std::size_t>(count));
  for (std::uint64_t index = 0; index < count; ++index) {
    // Row by row, as Imath lays a matrix out.
    const auto row = Each<double, 16>();
    matrices.emplace_back(row.at(0), row.at(1), row.at(2), row.at(3), row.at(4),
                          row.at(5), row.at(6), row.at(7), row.at(8), row.at(9),
                          row.at(10), row.at(11), row.at(12), row.at(13),
                          row.at(14), row.at(15));
  }
  return storage_->KeepArray(std::move(matrices));
}

Primvar ChangeSetReader::ReadPrimvar() {
  Primvar primvar;
  primvar.name = String();
  primvar.rate = in_.GetEnum(device::PrimvarRate::kPerCorner);
  primvar.components = in_.Get<std::uint32_t>();
  primvar.floats = Array<float>();
  primvar.integers = Array<std::int32_t>();
  primvar.indices = Array<std::uint32_t>();
  return primvar;
}

device::Instance ChangeSetReader::ReadInstance() {
  device::Instance instance;
  instance.object_to_world = Matrices();
  instance.primvars = List<Primvar>([this] { return ReadPrimvar(); });
  return instance;
}

device::Emission ChangeSetReader::ReadEmission() {
  device::Emission emission;
  emission.intensity = in_.Get<float>();
  emission.exposure = in_.Get<float>();
  emission.normalization = in_.GetEnum(device::Normalization::kNormalized);
  emission.color = ReadColor();
  emission.color_temperature = Optional<float>();
  return emission;
}

Prototype ChangeSetReader::ReadPrototype() {
  Prototype prototype;
  prototype.id = in_.Get<device::PrototypeId>();
  prototype.path = String();
  prototype.points = List<std::span<const Float3>>([this] { return Points(); });
  prototype.triangles = Triangles();
  prototype.source_faces = Array<std::uint32_t>();
  prototype.face_vertex_counts = Array<std::uint32_t>();
  prototype.normals = ReadPrimvar();
  prototype.primvars = List<Primvar>([this] { return ReadPrimvar(); });
  prototype.sidedness = in_.GetEnum(device::Sidedness::kDoubleSided);
  prototype.materials = Array<device::MaterialId>();
  prototype.triangle_materials = Array<std::uint32_t>();
  prototype.instances =
      List<device::Instance>([this] { return ReadInstance(); });
  if (HasNext()) {
    prototype.emission = ReadEmission();
  }
  return prototype;
}

device::UpdatedPrototype ChangeSetReader::ReadUpdated() {
  device::UpdatedPrototype updated{.prototype = ReadPrototype()};
  const auto bits = in_.Get<std::uint8_t>();
  if ((static_cast<unsigned>(bits) >> kFlags.size()) != 0U) {
    in_.Fail();
  }
  for (std::size_t bit = 0; bit < kFlags.size(); ++bit) {
    if (((static_cast<unsigned>(bits) >> bit) & 1U) != 0U) {
      updated.changes = updated.changes | kFlags.at(bit);
    }
  }
  return updated;
}

Light::Dome ChangeSetReader::ReadDome() {
  Light::Dome dome;
  dome.texture = Optional<device::TextureId>();
  dome.format = in_.GetEnum(device::DomeTextureFormat::kCubeMapVerticalCross);
  const std::span<const Imath::M44d> orientation = Matrices();
  if (orientation.size() == 1) {
    dome.orientation = orientation.front();
  } else {
    in_.Fail();
  }
  dome.portals = Array<device::LightId>();
  return dome;
}

Light::Shape ChangeSetReader::ReadShape() {
  switch (in_.Get<std::uint8_t>()) {
    case 0:
      return Light::Sphere{.radius = in_.Get<double>()};
    case 1: {
      Light::Rect rect{
          .width = in_.Get<double>(),
          .height = in_.Get<double>(),
          .texture = std::nullopt,
      };
      rect.texture = Optional<device::TextureId>();
      return rect;
    }
    case 2:
      return Light::Disk{.radius = in_.Get<double>()};
    case 3:
      return Light::Cylinder{
          .length = in_.Get<double>(),
          .radius = in_.Get<double>(),
      };
    case 4:
      return Light::Distant{.angle = in_.Get<double>()};
    case 5:
      return ReadDome();
    case 6:
      return Light::Portal{
          .width = in_.Get<double>(),
          .height = in_.Get<double>(),
      };
    default:
      in_.Fail();
      return {};
  }
}

device::IesProfile ChangeSetReader::ReadIes() {
  device::IesProfile profile;
  profile.vertical_angles = Array<float>();
  profile.horizontal_angles = Array<float>();
  profile.candelas = Array<float>();
  profile.power = in_.Get<float>();
  profile.normalization = in_.GetEnum(device::Normalization::kNormalized);
  return profile;
}

Light ChangeSetReader::ReadLight() {
  Light light;
  light.id = in_.Get<device::LightId>();
  light.path = String();
  light.shape = ReadShape();
  light.intensity = in_.Get<float>();
  light.exposure = in_.Get<float>();
  light.normalization = in_.GetEnum(device::Normalization::kNormalized);
  light.color = ReadColor();
  light.color_temperature = Optional<float>();
  light.cone_angle = in_.Get<float>();
  if (HasNext()) {
    light.ies_profile = ReadIes();
  }
  light.instances = List<device::Instance>([this] { return ReadInstance(); });
  light.tilt_factors = Array<float>();
  return light;
}

ParameterValue ChangeSetReader::ReadSpanValue(ValueIndex index) {
  switch (index) {
    case ValueIndex::kInts:
      return Array<std::int32_t>();
    case ValueIndex::kFloats:
      return Array<float>();
    case ValueIndex::kStrings:
      return List<std::string_view>([this] { return String(); });
    default:
      in_.Fail();
      return {};
  }
}

ParameterValue ChangeSetReader::ReadValue() {
  const auto index = static_cast<ValueIndex>(in_.Get<std::uint8_t>());
  switch (index) {
    case ValueIndex::kBool:
      return HasNext();
    case ValueIndex::kInt:
      return in_.Get<std::int32_t>();
    case ValueIndex::kFloat:
      return in_.Get<float>();
    case ValueIndex::kFloat2:
      return Each<float, 2>();
    case ValueIndex::kFloat3:
      return Each<float, 3>();
    case ValueIndex::kFloat4:
      return Each<float, 4>();
    case ValueIndex::kFloat9:
      return Each<float, 9>();
    case ValueIndex::kFloat16:
      return Each<float, 16>();
    case ValueIndex::kColor:
      return ReadColor();
    case ValueIndex::kColorAlpha:
      return ReadColorAlpha();
    case ValueIndex::kString:
      return String();
    case ValueIndex::kTexture:
      return in_.Get<device::TextureId>();
    default:
      return ReadSpanValue(index);
  }
}

device::MaterialNode ChangeSetReader::ReadNode() {
  device::MaterialNode node;
  node.name = String();
  node.kind = in_.GetEnum(device::ShaderKind::kOsl);
  node.shader = String();
  node.parameters = List<device::Parameter>([this] {
    device::Parameter parameter;
    parameter.name = String();
    parameter.value = ReadValue();
    return parameter;
  });
  node.connections = List<device::Connection>([this] {
    device::Connection connection;
    connection.input = String();
    connection.node = in_.Get<std::uint32_t>();
    connection.output = String();
    return connection;
  });
  return node;
}

MaterialNetwork ChangeSetReader::ReadMaterial() {
  MaterialNetwork material;
  material.id = in_.Get<device::MaterialId>();
  material.path = String();
  material.nodes = List<device::MaterialNode>([this] { return ReadNode(); });
  material.surface.node = in_.Get<std::uint32_t>();
  material.surface.name = String();
  return material;
}

device::Camera ChangeSetReader::ReadCamera() {
  device::Camera camera;
  camera.id = in_.Get<device::CameraId>();
  camera.path = String();
  camera.projection = in_.GetEnum(device::Projection::kOrthographic);
  camera.camera_to_world = Matrices();
  camera.focal_length = in_.Get<double>();
  camera.aperture = Each<double, 2>();
  camera.aperture_offset = Each<double, 2>();
  camera.clipping_range = Each<double, 2>();
  camera.f_stop = in_.Get<double>();
  camera.focus_distance = in_.Get<double>();
  camera.exposure_scale = in_.Get<float>();
  return camera;
}

device::Texture ChangeSetReader::ReadTexture() {
  device::Texture texture;
  texture.id = in_.Get<device::TextureId>();
  texture.file = String();
  texture.color_space = String();
  return texture;
}

device::PrototypeChanges ChangeSetReader::ReadPrototypes() {
  device::PrototypeChanges changes;
  changes.added =
      Prims<&device::ChangeSet::prototypes>([this] { return ReadPrototype(); });
  changes.updated =
      List<device::UpdatedPrototype>([this] { return ReadUpdated(); });
  changes.removed = Array<device::PrototypeId>();
  return changes;
}

device::ChangeSet ChangeSetReader::Read() {
  device::ChangeSet changes;
  changes.ids = ReadIdCounts();
  changes.prototypes = ReadPrototypes();
  changes.lights =
      ReadChanges<&device::ChangeSet::lights>([this] { return ReadLight(); });
  changes.materials = ReadChanges<&device::ChangeSet::materials>(
      [this] { return ReadMaterial(); });
  changes.cameras =
      ReadChanges<&device::ChangeSet::cameras>([this] { return ReadCamera(); });
  changes.textures = ReadChanges<&device::ChangeSet::textures>(
      [this] { return ReadTexture(); });
  return changes;
}

// The error of a payload that does not read as a change set.
core::Error NotAChangeSet() {
  return {core::ErrorCode::kOutOfRange,
          "a change set from the coordinator does not read as one"};
}

}  // namespace

void WriteChangeSet(const device::ChangeSet& changes, WireWriter& out) {
  PutIdCounts(out, changes.ids);
  PutList(out, changes.prototypes.added, PutPrototype);
  PutList(out, changes.prototypes.updated, PutUpdated);
  out.PutArray(changes.prototypes.removed);
  PutChanges(out, changes.lights, PutLight);
  PutChanges(out, changes.materials, PutMaterial);
  PutChanges(out, changes.cameras, PutCamera);
  PutChanges(out, changes.textures, PutTexture);
}

std::expected<ReceivedChangeSet, core::Error> ReadChangeSet(
    std::span<const std::byte> payload) {
  ReceivedChangeSet received;
  ChangeSetReader reader(payload, received.storage_);
  received.view_ = reader.Read();
  if (!reader.HasSucceeded()) {
    return std::unexpected(NotAChangeSet());
  }
  return received;
}

std::expected<ChangeSetApart, core::Error> ReadChangeSetApart(
    std::span<const std::byte> payload) {
  ChangeSetApart read;
  ChangeSetReader::Apart apart;
  ChangeSetReader reader(payload, read.rest.storage_, &apart);
  read.rest.view_ = reader.Read();
  if (!reader.HasSucceeded()) {
    return std::unexpected(NotAChangeSet());
  }
  read.prims.reserve(apart.size());
  for (auto& [storage, alone] : apart) {
    ReceivedChangeSet& prim = read.prims.emplace_back();
    prim.storage_ = std::move(storage);
    prim.view_ = alone;
  }
  return read;
}

}  // namespace umbra::remote::internal
