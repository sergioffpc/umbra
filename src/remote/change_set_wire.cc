// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a change set is written to and read from a payload; the layout is in
// src/remote/change_set_wire.h.
//
// 1. Writing walks the ChangeSet's members in order, and each prim's fields
//    in the order of its struct, putting numbers and strings into the
//    writer's chunks and viewing arrays in place.
// 2. Reading walks the same order. Each array and string is copied into an
//    array of the result's storage, and each struct of views is rebuilt
//    over those arrays, then kept there too, so the views of the result
//    point into nothing else. Float3s and matrices are read one by one, as
//    arrays of their floats and doubles, and built from them, since Imath's
//    types are not trivially copyable.
// 3. Every enum is checked against its last enumerator and every variant's
//    index against its alternatives; a payload that fails a check, or a
//    read, or holds bytes after the change set, is refused whole.

#include "change_set_wire.h"

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <array>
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

// --- Writing -------------------------------------------------------------

// Writes `value`, if any: a byte, 1 when the value follows.
template <typename T>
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
  out.PutArray(instance.object_to_world);
  PutList(out, instance.primvars, PutPrimvar);
}

void PutEmission(WireWriter& out, const device::Emission& emission) {
  out.Put(emission.intensity);
  out.Put(emission.exposure);
  out.Put(emission.normalization);
  out.Put(emission.color);
  PutOptional(out, emission.color_temperature);
}

void PutPrototype(WireWriter& out, const Prototype& prototype) {
  out.Put(prototype.id);
  out.PutString(prototype.path);
  PutList(out, prototype.points,
          [](WireWriter& writer, std::span<const Float3> points) {
            writer.PutArray(points);
          });
  out.PutArray(prototype.triangles);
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
        if constexpr (std::is_same_v<Alternative, Light::Rect>) {
          out.Put(alternative.width);
          out.Put(alternative.height);
          PutOptional(out, alternative.texture);
        } else if constexpr (std::is_same_v<Alternative, Light::Dome>) {
          PutOptional(out, alternative.texture);
          out.Put(alternative.format);
          out.PutArray(std::span(&alternative.orientation, 1));
          out.PutArray(alternative.portals);
        } else {
          // Sphere, Disk, Cylinder, Distant and Portal: doubles that fill
          // the struct.
          out.Put(alternative);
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
  out.Put(light.color);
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
        } else {
          out.Put(held);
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
  out.PutArray(camera.camera_to_world);
  out.Put(camera.focal_length);
  out.Put(camera.aperture);
  out.Put(camera.aperture_offset);
  out.Put(camera.clipping_range);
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
  // Reads `payload`, keeping what it reads in `storage`; both outlive it.
  ChangeSetReader(std::span<const std::byte> payload
                      UMBRA_LIFETIME_CAPTURE_BY_THIS,
                  Storage& storage UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : in_(payload), storage_(&storage) {}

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

  // The next optional value of T.
  template <typename T>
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

  std::span<const Float3> Points();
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

  // The changes of one kind, each prim read by `read`.
  template <typename View, typename Id, typename Read>
  device::Changes<View, Id> ReadChanges(const Read& read) {
    device::Changes<View, Id> changes;
    changes.added = List<View>(read);
    changes.updated = List<View>(read);
    changes.removed = Array<Id>();
    return changes;
  }

  // The payload.
  WireReader in_;
  // Where what is read is kept; never null.
  Storage* storage_;
};

std::span<const Float3> ChangeSetReader::Points() {
  const std::uint64_t count = in_.GetCount(sizeof(Float3));
  std::vector<Float3> points;
  points.reserve(static_cast<std::size_t>(count));
  for (std::uint64_t index = 0; index < count; ++index) {
    // Its value, then its padding, which is left 0.
    const auto floats = in_.Get<std::array<float, 4>>();
    points.push_back({
        .value = Imath::V3f(floats.at(0), floats.at(1), floats.at(2)),
        .padding = 0.0F,
    });
  }
  return storage_->KeepArray(std::move(points));
}

std::span<const Imath::M44d> ChangeSetReader::Matrices() {
  const std::uint64_t count = in_.GetCount(sizeof(Imath::M44d));
  std::vector<Imath::M44d> matrices;
  matrices.reserve(static_cast<std::size_t>(count));
  for (std::uint64_t index = 0; index < count; ++index) {
    // Row by row, as Imath lays a matrix out.
    const auto row = in_.Get<std::array<double, 16>>();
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
  emission.color = in_.Get<device::Color>();
  emission.color_temperature = Optional<float>();
  return emission;
}

Prototype ChangeSetReader::ReadPrototype() {
  Prototype prototype;
  prototype.id = in_.Get<device::PrototypeId>();
  prototype.path = String();
  prototype.points = List<std::span<const Float3>>([this] { return Points(); });
  prototype.triangles = Array<device::Triangle>();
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
      return in_.Get<Light::Sphere>();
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
      return in_.Get<Light::Disk>();
    case 3:
      return in_.Get<Light::Cylinder>();
    case 4:
      return in_.Get<Light::Distant>();
    case 5:
      return ReadDome();
    case 6:
      return in_.Get<Light::Portal>();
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
  light.color = in_.Get<device::Color>();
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
      return in_.Get<std::array<float, 2>>();
    case ValueIndex::kFloat3:
      return in_.Get<std::array<float, 3>>();
    case ValueIndex::kFloat4:
      return in_.Get<std::array<float, 4>>();
    case ValueIndex::kFloat9:
      return in_.Get<std::array<float, 9>>();
    case ValueIndex::kFloat16:
      return in_.Get<std::array<float, 16>>();
    case ValueIndex::kColor:
      return in_.Get<device::Color>();
    case ValueIndex::kColorAlpha:
      return in_.Get<device::ColorAlpha>();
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
  camera.aperture = in_.Get<std::array<double, 2>>();
  camera.aperture_offset = in_.Get<std::array<double, 2>>();
  camera.clipping_range = in_.Get<std::array<double, 2>>();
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
  changes.added = List<Prototype>([this] { return ReadPrototype(); });
  changes.updated =
      List<device::UpdatedPrototype>([this] { return ReadUpdated(); });
  changes.removed = Array<device::PrototypeId>();
  return changes;
}

device::ChangeSet ChangeSetReader::Read() {
  device::ChangeSet changes;
  changes.ids = in_.Get<device::IdCounts>();
  changes.prototypes = ReadPrototypes();
  changes.lights =
      ReadChanges<Light, device::LightId>([this] { return ReadLight(); });
  changes.materials = ReadChanges<MaterialNetwork, device::MaterialId>(
      [this] { return ReadMaterial(); });
  changes.cameras = ReadChanges<device::Camera, device::CameraId>(
      [this] { return ReadCamera(); });
  changes.textures = ReadChanges<device::Texture, device::TextureId>(
      [this] { return ReadTexture(); });
  return changes;
}

}  // namespace

void WriteChangeSet(const device::ChangeSet& changes, WireWriter& out) {
  out.Put(changes.ids);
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
    return std::unexpected(
        core::Error(core::ErrorCode::kOutOfRange,
                    "a change set from the coordinator does not read as one"));
  }
  return received;
}

}  // namespace umbra::remote::internal
