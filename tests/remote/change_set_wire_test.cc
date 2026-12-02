// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the change set as it crosses the network
// (src/remote/change_set_wire.h). In a distributed render every commit's
// change set goes from the coordinator to each worker, and a worker's
// devices build their render data from what it reads; were a field lost or
// changed on the way, a worker would render another stage than the
// coordinator, and its passes would merge into the film as noise that no
// sample count averages away. So what a worker reads must be what the
// coordinator wrote, field for field.
//
// The tests write a change set as the coordinator does, join the parts the
// writer gives as a connection delivers them one after another, read them
// as a worker does, and compare the change set read with the one written,
// every member of every prim. Nothing in between computes: the wire copies
// each number's bytes, so the comparison is exact, not within a tolerance.
// They cover each kind of content (meshes and the instances that flatten
// an instancer, lights of every shape, materials with a parameter of every
// type, cameras, textures and removals), the empty change set and a
// maximal one that holds every kind at once, with arrays large enough that
// the writer sends them in place rather than copying them.
//
// The other half is refusal. A worker reads whatever answers at its
// coordinator's address, so a payload cut short, or with a byte no field
// takes, must fail whole with kOutOfRange, never read as another change
// set: a worker that rendered one would merge a wrong stage silently.

#include "change_set_wire.h"

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <numbers>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/device/change_set.h"
#include "umbra/device/film.h"
#include "umbra/device/render_data.h"
#include "wire.h"

namespace umbra::remote::internal {
namespace {

using device::Camera;
using device::CameraId;
using device::ChangeFlags;
using device::ChangeSet;
using device::Float3;
using device::Instance;
using device::Light;
using device::LightId;
using device::MaterialId;
using device::MaterialNetwork;
using device::Primvar;
using device::Prototype;
using device::PrototypeId;
using device::Texture;
using device::TextureId;
using device::UpdatedPrototype;

// --- Writing and reading -------------------------------------------------

// The payload the coordinator sends for `changes`: the parts of the
// writer, joined as a connection sends them, one after another.
std::vector<std::byte> Encoded(const ChangeSet& changes) {
  WireWriter writer;
  WriteChangeSet(changes, writer);
  std::vector<std::byte> bytes;
  for (const std::span<const std::byte> part : writer.parts()) {
    bytes.insert(bytes.end(), part.begin(), part.end());
  }
  EXPECT_EQ(bytes.size(), writer.size());
  return bytes;
}

// What a worker reads of `changes`. The payload is overwritten once read,
// as a connection reuses its buffer for the next message, so a change set
// read that still pointed into it would no longer compare equal.
std::expected<ReceivedChangeSet, core::Error> RoundTrip(
    const ChangeSet& changes) {
  std::vector<std::byte> payload = Encoded(changes);
  auto read = ReadChangeSet(payload);
  std::ranges::fill(payload, std::byte{0xA5});
  return read;
}

// Checks that reading `payload` is refused, as a payload that does not read
// as a change set.
void ExpectRefused(std::span<const std::byte> payload) {
  const auto read = ReadChangeSet(payload);
  ASSERT_FALSE(read.has_value());
  EXPECT_EQ(read.error().code(), core::ErrorCode::kOutOfRange);
}

// The offset of the first byte after `text` in `payload`: where the field
// that follows a string the test made unique begins.
std::size_t After(std::span<const std::byte> payload, std::string_view text) {
  const auto bytes = std::as_bytes(std::span(text));
  const auto found = std::ranges::search(payload, bytes);
  EXPECT_FALSE(found.empty()) << text;
  return static_cast<std::size_t>(found.end() - payload.begin());
}

// --- Comparing -----------------------------------------------------------

// Each overload checks that `actual`, read, holds what `expected`, written,
// held, member for member, and that their arrays have the same elements.
// They are declared before they are defined, since the templates call the
// overloads of the structs and the structs call the templates.

template <typename T>
  requires std::equality_comparable<T>
void ExpectSame(const T& expected, const T& actual);
template <typename T>
void ExpectSame(std::span<const T> expected, std::span<const T> actual);
template <typename T>
void ExpectSame(const std::optional<T>& expected,
                const std::optional<T>& actual);
template <typename View, typename Id>
void ExpectSame(const device::Changes<View, Id>& expected,
                const device::Changes<View, Id>& actual);
void ExpectSame(const Float3& expected, const Float3& actual);
void ExpectSame(const device::Color& expected, const device::Color& actual);
void ExpectSame(const device::ColorAlpha& expected,
                const device::ColorAlpha& actual);
void ExpectSame(const Primvar& expected, const Primvar& actual);
void ExpectSame(const Instance& expected, const Instance& actual);
void ExpectSame(const device::Emission& expected,
                const device::Emission& actual);
void ExpectSame(const Prototype& expected, const Prototype& actual);
void ExpectSame(const UpdatedPrototype& expected,
                const UpdatedPrototype& actual);
void ExpectSame(const Light::Sphere& expected, const Light::Sphere& actual);
void ExpectSame(const Light::Rect& expected, const Light::Rect& actual);
void ExpectSame(const Light::Disk& expected, const Light::Disk& actual);
void ExpectSame(const Light::Cylinder& expected, const Light::Cylinder& actual);
void ExpectSame(const Light::Distant& expected, const Light::Distant& actual);
void ExpectSame(const Light::Dome& expected, const Light::Dome& actual);
void ExpectSame(const Light::Portal& expected, const Light::Portal& actual);
void ExpectSame(const Light::Shape& expected, const Light::Shape& actual);
void ExpectSame(const device::IesProfile& expected,
                const device::IesProfile& actual);
void ExpectSame(const Light& expected, const Light& actual);
void ExpectSame(const device::ParameterValue& expected,
                const device::ParameterValue& actual);
void ExpectSame(const device::Parameter& expected,
                const device::Parameter& actual);
void ExpectSame(const device::Connection& expected,
                const device::Connection& actual);
void ExpectSame(const device::MaterialNode& expected,
                const device::MaterialNode& actual);
void ExpectSame(const MaterialNetwork& expected, const MaterialNetwork& actual);
void ExpectSame(const Camera& expected, const Camera& actual);
void ExpectSame(const Texture& expected, const Texture& actual);
void ExpectSame(const device::PrototypeChanges& expected,
                const device::PrototypeChanges& actual);
void ExpectSame(const device::IdCounts& expected,
                const device::IdCounts& actual);
void ExpectSame(const ChangeSet& expected, const ChangeSet& actual);

// A value with ==: numbers, ids, enums, strings, fixed arrays, matrices.
template <typename T>
  requires std::equality_comparable<T>
void ExpectSame(const T& expected, const T& actual) {
  EXPECT_EQ(expected, actual);
}

// An array: as many elements, each the same, in the same order.
template <typename T>
void ExpectSame(std::span<const T> expected, std::span<const T> actual) {
  ASSERT_EQ(expected.size(), actual.size());
  std::size_t index = 0;
  for (const auto& [written, read] : std::views::zip(expected, actual)) {
    SCOPED_TRACE(::testing::Message() << "element " << index++);
    ExpectSame(written, read);
  }
}

// An optional value: present in both, and the same, or in neither.
template <typename T>
void ExpectSame(const std::optional<T>& expected,
                const std::optional<T>& actual) {
  ASSERT_EQ(expected.has_value(), actual.has_value());
  if (expected.has_value() && actual.has_value()) {
    ExpectSame(*expected, *actual);
  }
}

template <typename View, typename Id>
void ExpectSame(const device::Changes<View, Id>& expected,
                const device::Changes<View, Id>& actual) {
  {
    SCOPED_TRACE("added");
    ExpectSame(expected.added, actual.added);
  }
  {
    SCOPED_TRACE("updated");
    ExpectSame(expected.updated, actual.updated);
  }
  SCOPED_TRACE("removed");
  ExpectSame(expected.removed, actual.removed);
}

// A point: its value. Its padding is unread, and a worker sets it to 0.
void ExpectSame(const Float3& expected, const Float3& actual) {
  EXPECT_EQ(expected.value, actual.value);
}

void ExpectSame(const device::Color& expected, const device::Color& actual) {
  EXPECT_EQ(expected.rgb, actual.rgb);
}

void ExpectSame(const device::ColorAlpha& expected,
                const device::ColorAlpha& actual) {
  EXPECT_EQ(expected.rgb, actual.rgb);
  EXPECT_EQ(expected.alpha, actual.alpha);
}

void ExpectSame(const Primvar& expected, const Primvar& actual) {
  SCOPED_TRACE(expected.name);
  EXPECT_EQ(expected.name, actual.name);
  EXPECT_EQ(expected.rate, actual.rate);
  EXPECT_EQ(expected.components, actual.components);
  ExpectSame(expected.floats, actual.floats);
  ExpectSame(expected.integers, actual.integers);
  ExpectSame(expected.indices, actual.indices);
}

void ExpectSame(const Instance& expected, const Instance& actual) {
  ExpectSame(expected.object_to_world, actual.object_to_world);
  ExpectSame(expected.primvars, actual.primvars);
}

void ExpectSame(const device::Emission& expected,
                const device::Emission& actual) {
  EXPECT_EQ(expected.intensity, actual.intensity);
  EXPECT_EQ(expected.exposure, actual.exposure);
  EXPECT_EQ(expected.normalization, actual.normalization);
  ExpectSame(expected.color, actual.color);
  ExpectSame(expected.color_temperature, actual.color_temperature);
}

void ExpectSame(const Prototype& expected, const Prototype& actual) {
  SCOPED_TRACE(expected.path);
  EXPECT_EQ(expected.id, actual.id);
  EXPECT_EQ(expected.path, actual.path);
  ExpectSame(expected.points, actual.points);
  ExpectSame(expected.triangles, actual.triangles);
  ExpectSame(expected.source_faces, actual.source_faces);
  ExpectSame(expected.face_vertex_counts, actual.face_vertex_counts);
  ExpectSame(expected.normals, actual.normals);
  ExpectSame(expected.primvars, actual.primvars);
  EXPECT_EQ(expected.sidedness, actual.sidedness);
  ExpectSame(expected.materials, actual.materials);
  ExpectSame(expected.triangle_materials, actual.triangle_materials);
  ExpectSame(expected.instances, actual.instances);
  ExpectSame(expected.emission, actual.emission);
}

void ExpectSame(const UpdatedPrototype& expected,
                const UpdatedPrototype& actual) {
  ExpectSame(expected.prototype, actual.prototype);
  EXPECT_EQ(expected.changes, actual.changes);
}

void ExpectSame(const Light::Sphere& expected, const Light::Sphere& actual) {
  EXPECT_EQ(expected.radius, actual.radius);
}

void ExpectSame(const Light::Rect& expected, const Light::Rect& actual) {
  EXPECT_EQ(expected.width, actual.width);
  EXPECT_EQ(expected.height, actual.height);
  EXPECT_EQ(expected.texture, actual.texture);
}

void ExpectSame(const Light::Disk& expected, const Light::Disk& actual) {
  EXPECT_EQ(expected.radius, actual.radius);
}

void ExpectSame(const Light::Cylinder& expected,
                const Light::Cylinder& actual) {
  EXPECT_EQ(expected.length, actual.length);
  EXPECT_EQ(expected.radius, actual.radius);
}

void ExpectSame(const Light::Distant& expected, const Light::Distant& actual) {
  EXPECT_EQ(expected.angle, actual.angle);
}

void ExpectSame(const Light::Dome& expected, const Light::Dome& actual) {
  EXPECT_EQ(expected.texture, actual.texture);
  EXPECT_EQ(expected.format, actual.format);
  EXPECT_EQ(expected.orientation, actual.orientation);
  ExpectSame(expected.portals, actual.portals);
}

void ExpectSame(const Light::Portal& expected, const Light::Portal& actual) {
  EXPECT_EQ(expected.width, actual.width);
  EXPECT_EQ(expected.height, actual.height);
}

// A shape: the same alternative, with the same sizes.
void ExpectSame(const Light::Shape& expected, const Light::Shape& actual) {
  ASSERT_EQ(expected.index(), actual.index());
  std::visit(
      [&actual](const auto& held) {
        using Held = std::remove_cvref_t<decltype(held)>;
        ExpectSame(held, std::get<Held>(actual));
      },
      expected);
}

void ExpectSame(const device::IesProfile& expected,
                const device::IesProfile& actual) {
  ExpectSame(expected.vertical_angles, actual.vertical_angles);
  ExpectSame(expected.horizontal_angles, actual.horizontal_angles);
  ExpectSame(expected.candelas, actual.candelas);
  EXPECT_EQ(expected.power, actual.power);
  EXPECT_EQ(expected.normalization, actual.normalization);
}

void ExpectSame(const Light& expected, const Light& actual) {
  SCOPED_TRACE(expected.path);
  EXPECT_EQ(expected.id, actual.id);
  EXPECT_EQ(expected.path, actual.path);
  ExpectSame(expected.shape, actual.shape);
  EXPECT_EQ(expected.intensity, actual.intensity);
  EXPECT_EQ(expected.exposure, actual.exposure);
  EXPECT_EQ(expected.normalization, actual.normalization);
  ExpectSame(expected.color, actual.color);
  ExpectSame(expected.color_temperature, actual.color_temperature);
  EXPECT_EQ(expected.cone_angle, actual.cone_angle);
  ExpectSame(expected.ies_profile, actual.ies_profile);
  ExpectSame(expected.instances, actual.instances);
  ExpectSame(expected.tilt_factors, actual.tilt_factors);
}

// A parameter's value: the same alternative, holding the same value.
void ExpectSame(const device::ParameterValue& expected,
                const device::ParameterValue& actual) {
  ASSERT_EQ(expected.index(), actual.index());
  std::visit(
      [&actual](const auto& held) {
        using Held = std::remove_cvref_t<decltype(held)>;
        ExpectSame(held, std::get<Held>(actual));
      },
      expected);
}

void ExpectSame(const device::Parameter& expected,
                const device::Parameter& actual) {
  SCOPED_TRACE(expected.name);
  EXPECT_EQ(expected.name, actual.name);
  ExpectSame(expected.value, actual.value);
}

void ExpectSame(const device::Connection& expected,
                const device::Connection& actual) {
  EXPECT_EQ(expected.input, actual.input);
  EXPECT_EQ(expected.node, actual.node);
  EXPECT_EQ(expected.output, actual.output);
}

void ExpectSame(const device::MaterialNode& expected,
                const device::MaterialNode& actual) {
  SCOPED_TRACE(expected.name);
  EXPECT_EQ(expected.name, actual.name);
  EXPECT_EQ(expected.kind, actual.kind);
  EXPECT_EQ(expected.shader, actual.shader);
  ExpectSame(expected.parameters, actual.parameters);
  ExpectSame(expected.connections, actual.connections);
}

void ExpectSame(const MaterialNetwork& expected,
                const MaterialNetwork& actual) {
  SCOPED_TRACE(expected.path);
  EXPECT_EQ(expected.id, actual.id);
  EXPECT_EQ(expected.path, actual.path);
  ExpectSame(expected.nodes, actual.nodes);
  EXPECT_EQ(expected.surface.node, actual.surface.node);
  EXPECT_EQ(expected.surface.name, actual.surface.name);
}

void ExpectSame(const Camera& expected, const Camera& actual) {
  SCOPED_TRACE(expected.path);
  EXPECT_EQ(expected.id, actual.id);
  EXPECT_EQ(expected.path, actual.path);
  EXPECT_EQ(expected.projection, actual.projection);
  ExpectSame(expected.camera_to_world, actual.camera_to_world);
  EXPECT_EQ(expected.focal_length, actual.focal_length);
  EXPECT_EQ(expected.aperture, actual.aperture);
  EXPECT_EQ(expected.aperture_offset, actual.aperture_offset);
  EXPECT_EQ(expected.clipping_range, actual.clipping_range);
  EXPECT_EQ(expected.f_stop, actual.f_stop);
  EXPECT_EQ(expected.focus_distance, actual.focus_distance);
  EXPECT_EQ(expected.exposure_scale, actual.exposure_scale);
}

void ExpectSame(const Texture& expected, const Texture& actual) {
  EXPECT_EQ(expected.id, actual.id);
  EXPECT_EQ(expected.file, actual.file);
  EXPECT_EQ(expected.color_space, actual.color_space);
}

void ExpectSame(const device::PrototypeChanges& expected,
                const device::PrototypeChanges& actual) {
  {
    SCOPED_TRACE("added");
    ExpectSame(expected.added, actual.added);
  }
  {
    SCOPED_TRACE("updated");
    ExpectSame(expected.updated, actual.updated);
  }
  SCOPED_TRACE("removed");
  ExpectSame(expected.removed, actual.removed);
}

void ExpectSame(const device::IdCounts& expected,
                const device::IdCounts& actual) {
  EXPECT_EQ(expected.prototypes, actual.prototypes);
  EXPECT_EQ(expected.lights, actual.lights);
  EXPECT_EQ(expected.materials, actual.materials);
  EXPECT_EQ(expected.cameras, actual.cameras);
  EXPECT_EQ(expected.textures, actual.textures);
}

void ExpectSame(const ChangeSet& expected, const ChangeSet& actual) {
  ExpectSame(expected.ids, actual.ids);
  {
    SCOPED_TRACE("prototypes");
    ExpectSame(expected.prototypes, actual.prototypes);
  }
  {
    SCOPED_TRACE("lights");
    ExpectSame(expected.lights, actual.lights);
  }
  {
    SCOPED_TRACE("materials");
    ExpectSame(expected.materials, actual.materials);
  }
  {
    SCOPED_TRACE("cameras");
    ExpectSame(expected.cameras, actual.cameras);
  }
  SCOPED_TRACE("textures");
  ExpectSame(expected.textures, actual.textures);
}

// Writes `changes`, reads it back as a worker does, and checks that the
// worker holds the same change set.
void ExpectRoundTrip(const ChangeSet& changes) {
  const auto read = RoundTrip(changes);
  ASSERT_TRUE(read.has_value()) << read.error().message();
  ExpectSame(changes, read->view());
}

// --- The prims -------------------------------------------------------------

// The transform that moves a point by (x, y, z) meters, as a row vector
// times the matrix: the translation in the last row.
Imath::M44d Translation(double along_x, double along_y, double along_z) {
  Imath::M44d matrix;
  matrix.setTranslation(Imath::V3d(along_x, along_y, along_z));
  return matrix;
}

// A point at (x, y, z) meters.
Float3 Point(float along_x, float along_y, float along_z) {
  return {.value = Imath::V3f(along_x, along_y, along_z), .padding = 0.0F};
}

// The rotation of a quarter turn about +X, which takes a dome's +Y pole to
// a Z-up stage's +Z: the image of +Y, its second row, is +Z.
Imath::M44d YUpToZUp() {
  return {
      1.0, 0.0,  0.0, 0.0,  //
      0.0, 0.0,  1.0, 0.0,  //
      0.0, -1.0, 0.0, 0.0,  //
      0.0, 0.0,  0.0, 1.0,  //
  };
}

// A unit quad in its XY plane, two triangles, that moves half a meter along
// Z over the shutter: two motion samples of four points.
struct Quad {
  std::array<Float3, 4> at_open = {
      Point(0.0F, 0.0F, 0.0F),
      Point(1.0F, 0.0F, 0.0F),
      Point(1.0F, 1.0F, 0.0F),
      Point(0.0F, 1.0F, 0.0F),
  };
  std::array<Float3, 4> at_close = {
      Point(0.0F, 0.0F, 0.5F),
      Point(1.0F, 0.0F, 0.5F),
      Point(1.0F, 1.0F, 0.5F),
      Point(0.0F, 1.0F, 0.5F),
  };
  std::array<std::span<const Float3>, 2> points = {at_open, at_close};
  std::array<device::Triangle, 2> triangles = {
      {{0, 1, 2}, {0, 2, 3}},
  };
  // Both triangles come from the one source face, a quad.
  std::array<std::uint32_t, 2> source_faces = {0, 0};
  std::array<std::uint32_t, 1> face_vertex_counts = {4};
  // One normal, +Z, which every corner indexes.
  std::array<float, 3> normal = {0.0F, 0.0F, 1.0F};
  std::array<std::uint32_t, 6> corners = {0, 0, 0, 0, 0, 0};
  // Texture coordinates per point, and an integer label per face, one of
  // them negative.
  std::array<float, 8> st = {0.0F, 0.0F, 1.0F, 0.0F, 1.0F, 1.0F, 0.0F, 1.0F};
  std::array<std::int32_t, 1> label = {-7};
  std::array<Primvar, 2> primvars = {
      Primvar{
          .name = "st",
          .rate = device::PrimvarRate::kPerVertex,
          .components = 2,
          .floats = st,
          .integers = {},
          .indices = {},
      },
      Primvar{
          .name = "label",
          .rate = device::PrimvarRate::kPerFace,
          .components = 1,
          .floats = {},
          .integers = label,
          .indices = {},
      },
  };
  std::array<MaterialId, 2> materials = {
      MaterialId{2},
      MaterialId{9},
  };
  // The first triangle takes the mesh's material, the second its subset's.
  std::array<std::uint32_t, 2> triangle_materials = {0, 1};
  // Two placements: one that moves over the shutter, and one still, with a
  // constant primvar of its own that replaces the prototype's color.
  std::array<Imath::M44d, 2> moving = {
      Translation(0.0, 0.0, 0.0),
      Translation(0.25, 0.0, 0.0),
  };
  std::array<Imath::M44d, 1> still = {Translation(-3.0, 1.5, 2.0)};
  std::array<float, 3> red = {0.8F, 0.1F, 0.1F};
  std::array<Primvar, 1> instance_color = {
      Primvar{
          .name = "displayColor",
          .rate = device::PrimvarRate::kConstant,
          .components = 3,
          .floats = red,
          .integers = {},
          .indices = {},
      },
  };
  std::array<Instance, 2> instances = {
      Instance{.object_to_world = moving, .primvars = {}},
      Instance{.object_to_world = still, .primvars = instance_color},
  };

  // The quad with every member given: a mesh light, double-sided, with
  // normals per corner and a material per triangle.
  [[nodiscard]] Prototype Whole() const {
    return {
        .id = PrototypeId{7},
        .path = "/World/Car/Body",
        .points = points,
        .triangles = triangles,
        .source_faces = source_faces,
        .face_vertex_counts = face_vertex_counts,
        .normals =
            {
                .name = "normals",
                .rate = device::PrimvarRate::kPerCorner,
                .components = 3,
                .floats = normal,
                .integers = {},
                .indices = corners,
            },
        .primvars = primvars,
        .sidedness = device::Sidedness::kDoubleSided,
        .materials = materials,
        .triangle_materials = triangle_materials,
        .instances = instances,
        .emission =
            device::Emission{
                .intensity = 5.0F,
                .exposure = 1.5F,
                .normalization = device::Normalization::kNormalized,
                .color = {.rgb = {1.0F, 0.5F, 0.25F}},
                .color_temperature = 3200.0F,
            },
    };
  }
};

// The lights: one of each shape, the optional textures given and not, and
// a spot shaped by an IES profile with tilt data.
struct Lights {
  std::array<Imath::M44d, 1> placement = {Translation(0.0, 4.0, 0.0)};
  std::array<Imath::M44d, 1> second_placement = {Translation(2.0, 4.0, 0.0)};
  std::array<Instance, 2> instances = {
      Instance{.object_to_world = placement, .primvars = {}},
      Instance{.object_to_world = second_placement, .primvars = {}},
  };
  std::array<LightId, 2> portals = {
      LightId{6},
      LightId{11},
  };
  // An IES profile over a hemisphere and a half, at one horizontal angle:
  // straight down, sideways and straight up.
  std::array<float, 3> vertical = {
      0.0F,
      std::numbers::pi_v<float> / 2.0F,
      std::numbers::pi_v<float>,
  };
  std::array<float, 1> horizontal = {0.0F};
  std::array<float, 3> candelas = {1200.0F, 300.0F, 0.0F};
  // How the profile's TILT scales each of the spot's two instances.
  std::array<float, 2> tilt = {0.875F, 1.0F};

  // A light of `shape` at `path`, under `id`, once placed, with the default
  // emission.
  [[nodiscard]] Light Of(LightId light_id, std::string_view path,
                         const Light::Shape& shape) const {
    Light light;
    light.id = light_id;
    light.path = path;
    light.shape = shape;
    light.instances = std::span(instances).first(1);
    return light;
  }

  // The spot: a disk that emits within a cone, its color shifted by a
  // blackbody, its emission shaped by the profile.
  [[nodiscard]] Light Spot() const {
    Light light = Of(LightId{12}, "/World/spot", Light::Disk{.radius = 0.05});
    light.intensity = 250.0F;
    light.exposure = -2.0F;
    light.normalization = device::Normalization::kNormalized;
    light.color = {
        .rgb = {1.0F, 0.9F, 0.7F},
    };
    light.color_temperature = 2700.0F;
    light.cone_angle = 30.0F;
    light.ies_profile = device::IesProfile{
        .vertical_angles = vertical,
        .horizontal_angles = horizontal,
        .candelas = candelas,
        .power = 412.5F,
        .normalization = device::Normalization::kNormalized,
    };
    light.instances = instances;
    light.tilt_factors = tilt;
    return light;
  }

  std::array<Light, 10> all = {
      Of(LightId{0}, "/World/bulb", Light::Sphere{.radius = 0.5}),
      Of(LightId{1}, "/World/panel",
         Light::Rect{.width = 2.0, .height = 1.0, .texture = TextureId{3}}),
      Of(LightId{2}, "/World/softbox",
         Light::Rect{.width = 0.5, .height = 0.75, .texture = std::nullopt}),
      Of(LightId{3}, "/World/disk", Light::Disk{.radius = 0.25}),
      Of(LightId{4}, "/World/tube",
         Light::Cylinder{.length = 2.0, .radius = 0.1}),
      Of(LightId{5}, "/World/sun", Light::Distant{.angle = 0.53}),
      Of(LightId{7}, "/World/sky",
         Light::Dome{
             .texture = TextureId{4},
             .format = device::DomeTextureFormat::kMirroredBall,
             .orientation = YUpToZUp(),
             .portals = portals,
         }),
      Of(LightId{8}, "/World/ambient",
         Light::Dome{
             .texture = std::nullopt,
             .format = device::DomeTextureFormat::kCubeMapVerticalCross,
             .orientation = Imath::M44d(),
             .portals = {},
         }),
      Of(LightId{6}, "/World/window",
         Light::Portal{.width = 1.2, .height = 0.8}),
      Spot(),
  };
};

// A 4x4 matrix parameter, row-major: a translation by (3, 2, 1), in the
// last row as Transforms are for row vectors.
constexpr std::array<float, 16> kShifted = {
    1.0F, 0.0F, 0.0F, 0.0F,  //
    0.0F, 1.0F, 0.0F, 0.0F,  //
    0.0F, 0.0F, 1.0F, 0.0F,  //
    3.0F, 2.0F, 1.0F, 1.0F,  //
};

// The materials: a MaterialX network with a parameter of every type a
// parameter takes, a connection between its nodes, and an OSL shader.
struct Materials {
  std::array<std::int32_t, 3> ints = {-1, 0, 2147483647};
  std::array<float, 4> floats = {0.0F, 0.25F, -1.5F, 1.0e30F};
  std::array<std::string_view, 2> strings = {"albedo", ""};
  // One parameter of each alternative of ParameterValue, in its order.
  std::array<device::Parameter, 15> parameters = {
      {
          {.name = "thin_walled", .value = true},
          {.name = "layers", .value = std::int32_t{-3}},
          {.name = "roughness", .value = 0.35F},
          {.name = "offset", .value = std::array<float, 2>{0.5F, -0.5F}},
          {.name = "normal", .value = std::array<float, 3>{0.0F, 0.0F, 1.0F}},
          {
              .name = "plane",
              .value = std::array<float, 4>{0.0F, 1.0F, 0.0F, 2.0F},
          },
          {
              .name = "basis",
              .value = std::array<float, 9>{1, 0, 0, 0, 1, 0, 0, 0, 1},
          },
          {
              .name = "transform",
              .value = kShifted,
          },
          {
              .name = "base_color",
              .value = device::Color{.rgb = {0.18F, 0.18F, 0.18F}},
          },
          {
              .name = "tint",
              .value =
                  device::ColorAlpha{.rgb = {1.0F, 0.0F, 0.5F}, .alpha = 0.5F},
          },
          {.name = "uv_set", .value = std::string_view("st")},
          {.name = "file", .value = TextureId{3}},
          {.name = "ramp_keys", .value = std::span<const std::int32_t>(ints)},
          {.name = "ramp_values", .value = std::span<const float>(floats)},
          {
              .name = "channels",
              .value = std::span<const std::string_view>(strings),
          },
      },
  };
  std::array<device::Connection, 1> connections = {
      {
          {.input = "base_color", .node = 1, .output = "out"},
      },
  };
  std::array<device::Parameter, 1> image_file = {
      {
          {.name = "file", .value = TextureId{3}},
      },
  };
  std::array<device::MaterialNode, 2> nodes = {
      {
          {
              .name = "Surface",
              .kind = device::ShaderKind::kMaterialX,
              .shader = "ND_standard_surface_surfaceshader",
              .parameters = parameters,
              .connections = connections,
          },
          {
              .name = "Texture",
              .kind = device::ShaderKind::kMaterialX,
              .shader = "ND_image_color3",
              .parameters = image_file,
              .connections = {},
          },
      },
  };
  std::array<device::MaterialNode, 1> osl_nodes = {
      {
          {
              .name = "Shader",
              .kind = device::ShaderKind::kOsl,
              .shader = "/show/shaders/car_paint.oso",
              .parameters = {},
              .connections = {},
          },
      },
  };
  std::array<MaterialNetwork, 2> all = {
      {
          {
              .id = MaterialId{2},
              .path = "/World/Looks/Car",
              .nodes = nodes,
              .surface = {.node = 0, .name = "out"},
          },
          {
              .id = MaterialId{9},
              .path = "/World/Looks/Paint",
              .nodes = osl_nodes,
              .surface = {.node = 0, .name = "Cout"},
          },
      },
  };
};

// The cameras: a perspective camera that moves over the shutter, with
// depth of field and a shifted film, and an orthographic one.
struct Cameras {
  std::array<Imath::M44d, 2> moving = {
      Translation(0.0, 1.0, 5.0),
      Translation(0.1, 1.0, 5.0),
  };
  std::array<Imath::M44d, 1> still = {Translation(0.0, 10.0, 0.0)};
  std::array<Camera, 2> all = {
      {
          {
              .id = CameraId{0},
              .path = "/World/cam",
              .projection = device::Projection::kPerspective,
              .camera_to_world = moving,
              .focal_length = 0.05,
              .aperture = {0.036, 0.024},
              .aperture_offset = {0.001, -0.002},
              .clipping_range = {0.1, 1.0e6},
              .f_stop = 2.8,
              .focus_distance = 4.5,
              .exposure_scale = 0.5F,
          },
          {
              .id = CameraId{1},
              .path = "/World/top",
              .projection = device::Projection::kOrthographic,
              .camera_to_world = still,
              .focal_length = 0.0,
              .aperture = {20.0, 20.0},
              .aperture_offset = {0.0, 0.0},
              .clipping_range = {0.0, 100.0},
              .f_stop = 0.0,
              .focus_distance = 0.0,
              .exposure_scale = 1.0F,
          },
      },
  };
};

// The textures: a UDIM set in sRGB, raw data, and one with no file or color
// space at all, which a string of no bytes must still cross as.
constexpr std::array<Texture, 3> kTextures = {
    {
        {
            .id = TextureId{3},
            .file = "/show/tex/body.<UDIM>.exr",
            .color_space = "sRGB Encoded Rec.709 (sRGB)",
        },
        {.id = TextureId{4}, .file = "/show/tex/sky.exr", .color_space = "Raw"},
        {.id = TextureId{5}, .file = "", .color_space = ""},
    },
};

// The largest id of each kind: removals near the top of the id range must
// not wrap.
constexpr std::uint32_t kTopId = std::numeric_limits<std::uint32_t>::max();

// The ids removed, of every kind, the lowest and the highest among them.
struct Removals {
  std::array<PrototypeId, 3> prototypes = {
      PrototypeId{0},
      PrototypeId{41},
      PrototypeId{kTopId},
  };
  std::array<LightId, 2> lights = {
      LightId{9},
      LightId{kTopId},
  };
  std::array<MaterialId, 1> materials = {
      MaterialId{0},
  };
  std::array<CameraId, 1> cameras = {
      CameraId{kTopId},
  };
  std::array<TextureId, 2> textures = {
      TextureId{1},
      TextureId{2},
  };
};

// The quad updated in part, once per change flag, then once with all six:
// each update gives the quad's members, whatever its flags, so that a
// worker that dropped a member, or a flag, would differ.
std::vector<UpdatedPrototype> Updates(const Quad& quad) {
  constexpr std::array<ChangeFlags, 7> kChanges = {
      ChangeFlags::kPlacement,
      ChangeFlags::kPoints,
      ChangeFlags::kTopology,
      ChangeFlags::kPrimvars,
      ChangeFlags::kMaterials,
      ChangeFlags::kEmission,
      ChangeFlags::kPlacement | ChangeFlags::kPoints | ChangeFlags::kTopology |
          ChangeFlags::kPrimvars | ChangeFlags::kMaterials |
          ChangeFlags::kEmission,
  };
  std::vector<UpdatedPrototype> updates;
  std::uint32_t next_id = 20;
  for (const ChangeFlags changes : kChanges) {
    Prototype prototype = quad.Whole();
    prototype.id = PrototypeId{next_id++};
    updates.push_back({.prototype = prototype, .changes = changes});
  }
  return updates;
}

// --- Round trips -----------------------------------------------------------

// The change set of a commit that changed nothing: every list empty, every
// id count 0. It still crosses, and a worker reads it as nothing to do.
TEST(ChangeSetWireTest, AnEmptyChangeSetSurvivesARoundTrip) {
  ExpectRoundTrip(ChangeSet{});
}

// The id counts size every device's tables; a change set that only frees
// the last ids of each kind changes them alone.
TEST(ChangeSetWireTest, TheIdCountsSurviveARoundTrip) {
  ChangeSet changes;
  changes.ids = {
      .prototypes = 1,
      .lights = 70000,
      .materials = 0,
      .cameras = kTopId,
      .textures = 3,
  };

  ExpectRoundTrip(changes);
}

// A mesh with every member given: points per motion sample, triangles and
// the faces they come from, normals per corner, primvars of floats and of
// integers, materials per triangle, moving and still instances, and the
// light it emits.
TEST(ChangeSetWireTest, AMeshSurvivesARoundTrip) {
  const Quad quad;
  const std::array<Prototype, 1> added = {quad.Whole()};
  ChangeSet changes;
  changes.ids.prototypes = 8;
  changes.prototypes.added = added;

  ExpectRoundTrip(changes);
}

// A mesh with nothing but its id, its path and one placement: the empty
// arrays, the empty normals and the missing emission cross as such, and
// do not read as the members of the next prim.
TEST(ChangeSetWireTest, AMeshWithEmptyMembersSurvivesARoundTrip) {
  const std::array<Imath::M44d, 1> identity = {Imath::M44d()};
  const std::array<Instance, 1> instances = {
      Instance{.object_to_world = identity, .primvars = {}},
  };
  std::array<Prototype, 2> added;
  added.at(0).id = PrototypeId{0};
  added.at(0).path = "/World/Empty";
  added.at(0).instances = instances;
  added.at(1).id = PrototypeId{1};
  added.at(1).path = "/World/AlsoEmpty";
  added.at(1).instances = instances;
  ChangeSet changes;
  changes.prototypes.added = added;

  ExpectRoundTrip(changes);
}

// An instancer reaches the devices flattened: one prototype with a
// placement per instance. A thousand instances, each at its own place,
// must all cross, in their order, since a primvar or a light's tilt factor
// refers to an instance by its position.
TEST(ChangeSetWireTest, AnInstancerFlattenedSurvivesARoundTrip) {
  constexpr std::size_t kInstances = 1000;
  std::vector<std::array<Imath::M44d, 1>> placements(kInstances);
  std::vector<Instance> instances(kInstances);
  for (std::size_t index = 0; index < kInstances; ++index) {
    const auto offset = static_cast<double>(index);
    placements.at(index) = {Translation(offset, 0.5 * offset, -offset)};
    instances.at(index) = {
        .object_to_world = placements.at(index),
        .primvars = {},
    };
  }
  const Quad quad;
  Prototype prototype = quad.Whole();
  prototype.instances = instances;
  const std::array<Prototype, 1> added = {prototype};
  ChangeSet changes;
  changes.prototypes.added = added;

  ExpectRoundTrip(changes);
}

// A mesh large enough that the writer sends its arrays where they lie
// rather than copying them into its chunks (wire.h): the parts joined
// must still read as the mesh, the arrays in their place among the small
// fields.
TEST(ChangeSetWireTest, AMeshWhoseArraysCrossInPlaceSurvivesARoundTrip) {
  // 64 KiB of points and 48 KiB of triangles, far above what the writer
  // copies.
  constexpr std::uint32_t kPoints = 4096;
  std::vector<Float3> grid(kPoints);
  std::vector<device::Triangle> triangles(kPoints);
  for (std::uint32_t index = 0; index < kPoints; ++index) {
    const auto along = static_cast<float>(index);
    grid.at(index) = Point(along, -along, 0.5F * along);
    triangles.at(index) = {index, (index + 1) % kPoints, (index + 2) % kPoints};
  }
  const std::array<std::span<const Float3>, 1> points = {grid};
  const Quad quad;
  Prototype prototype = quad.Whole();
  prototype.points = points;
  prototype.triangles = triangles;
  const std::array<Prototype, 1> added = {prototype};
  ChangeSet changes;
  changes.prototypes.added = added;

  ExpectRoundTrip(changes);
}

// A prototype updated in part crosses with its change flags: each flag
// alone, and all six together, reads back as written, with the members
// the update gives.
TEST(ChangeSetWireTest, EveryChangeFlagSurvivesARoundTrip) {
  const Quad quad;
  const std::vector<UpdatedPrototype> updated = Updates(quad);
  ChangeSet changes;
  changes.prototypes.updated = updated;

  ExpectRoundTrip(changes);
}

// A light of every shape, added and updated: the sizes of each shape, the
// optional textures of a rect and a dome present and absent, a dome's
// orientation and portals, and a spot's cone, blackbody, IES profile and
// per-instance tilt factors.
TEST(ChangeSetWireTest, ALightOfEveryShapeSurvivesARoundTrip) {
  const Lights lights;
  ChangeSet changes;
  changes.lights.added = lights.all;
  changes.lights.updated = std::span(lights.all).last(2);

  ExpectRoundTrip(changes);
}

// Materials as networks: a node with a parameter of every type a
// parameter takes, which a worker must read back as the same type and not
// merely the same bytes, a connection between nodes, and an OSL shader.
TEST(ChangeSetWireTest, AMaterialWithAParameterOfEveryTypeSurvivesARoundTrip) {
  const Materials materials;
  ChangeSet changes;
  changes.materials.added = materials.all;
  changes.materials.updated = std::span(materials.all).first(1);

  ExpectRoundTrip(changes);
}

// Cameras, perspective and orthographic: the projection, the motion
// samples of its transform, and every lens and film value a camera ray is
// built from.
TEST(ChangeSetWireTest, CamerasSurviveARoundTrip) {
  const Cameras cameras;
  ChangeSet changes;
  changes.cameras.added = cameras.all;
  changes.cameras.updated = std::span(cameras.all).first(1);

  ExpectRoundTrip(changes);
}

// Textures cross as their file and color space, a UDIM token and empty
// strings included.
TEST(ChangeSetWireTest, TexturesSurviveARoundTrip) {
  ChangeSet changes;
  changes.textures.added = kTextures;

  ExpectRoundTrip(changes);
}

// The ids removed, of every kind, up to the largest an id can be.
TEST(ChangeSetWireTest, RemovalsOfEveryKindSurviveARoundTrip) {
  const Removals removals;
  ChangeSet changes;
  changes.prototypes.removed = removals.prototypes;
  changes.lights.removed = removals.lights;
  changes.materials.removed = removals.materials;
  changes.cameras.removed = removals.cameras;
  changes.textures.removed = removals.textures;

  ExpectRoundTrip(changes);
}

// The change set with every kind added, updated and removed at once,
// arrays large enough to cross in place among them, with everything it
// views.
struct EveryKind {
  Quad quad;
  Lights lights;
  Materials materials;
  Cameras cameras;
  Removals removals;
  std::vector<UpdatedPrototype> updated = Updates(quad);
  std::vector<Float3> grid = std::vector<Float3>(1024, Point(1.0F, 2.0F, 3.0F));
  std::array<std::span<const Float3>, 1> points = {grid};
  std::array<Prototype, 2> added = {quad.Whole(), quad.Whole()};
  ChangeSet changes;

  EveryKind() {
    added.at(1).id = PrototypeId{8};
    added.at(1).points = points;
    changes.ids = {
        .prototypes = 30,
        .lights = 13,
        .materials = 10,
        .cameras = 2,
        .textures = 6,
    };
    changes.prototypes = {
        .added = added,
        .updated = updated,
        .removed = removals.prototypes,
    };
    changes.lights = {
        .added = lights.all,
        .updated = std::span(lights.all).last(1),
        .removed = removals.lights,
    };
    changes.materials = {
        .added = materials.all,
        .updated = std::span(materials.all).last(1),
        .removed = removals.materials,
    };
    changes.cameras = {
        .added = cameras.all,
        .updated = std::span(cameras.all).first(1),
        .removed = removals.cameras,
    };
    changes.textures = {
        .added = kTextures,
        .updated = {},
        .removed = removals.textures,
    };
  }
  EveryKind(const EveryKind&) = delete;
  EveryKind& operator=(const EveryKind&) = delete;
  EveryKind(EveryKind&&) = delete;
  EveryKind& operator=(EveryKind&&) = delete;
  ~EveryKind() = default;
};

// For each prim of `prims`, of the kind `kKind` holds, the change set that
// adds it alone.
template <auto kKind>
std::vector<ChangeSet> Alone(std::span<const PrimOf<kKind>> prims) {
  std::vector<ChangeSet> alone(prims.size());
  for (std::size_t index = 0; index < prims.size(); ++index) {
    (alone.at(index).*kKind).added = prims.subspan(index, 1);
  }
  return alone;
}

// The change set with every kind at once: the fields of one kind must not
// run into the next.
TEST(ChangeSetWireTest, AChangeSetOfEveryKindAtOnceSurvivesARoundTrip) {
  const EveryKind every;

  ExpectRoundTrip(every.changes);
}

// Read apart, as the coordinator's copy of the stage reads one, the change
// set holds each prim added or updated whole alone, in storage of its own,
// and the rest, the id counts, the removals and the prototypes updated in
// part, as one change set: together, what was written.
TEST(ChangeSetWireTest, AChangeSetReadApartHoldsEachWholePrimAlone) {
  const EveryKind every;
  const ChangeSet& changes = every.changes;
  std::vector<std::byte> payload = Encoded(changes);
  const auto apart = ReadChangeSetApart(payload);
  std::ranges::fill(payload, std::byte{0xA5});
  ASSERT_TRUE(apart.has_value());

  ChangeSet rest;
  rest.ids = changes.ids;
  rest.prototypes.updated = changes.prototypes.updated;
  rest.prototypes.removed = changes.prototypes.removed;
  rest.lights.removed = changes.lights.removed;
  rest.materials.removed = changes.materials.removed;
  rest.cameras.removed = changes.cameras.removed;
  rest.textures.removed = changes.textures.removed;
  ExpectSame(rest, apart->rest.view());
  std::vector<ChangeSet> alone;
  alone.append_range(Alone<&ChangeSet::prototypes>(changes.prototypes.added));
  alone.append_range(Alone<&ChangeSet::lights>(changes.lights.added));
  alone.append_range(Alone<&ChangeSet::lights>(changes.lights.updated));
  alone.append_range(Alone<&ChangeSet::materials>(changes.materials.added));
  alone.append_range(Alone<&ChangeSet::materials>(changes.materials.updated));
  alone.append_range(Alone<&ChangeSet::cameras>(changes.cameras.added));
  alone.append_range(Alone<&ChangeSet::cameras>(changes.cameras.updated));
  alone.append_range(Alone<&ChangeSet::textures>(changes.textures.added));
  ASSERT_EQ(apart->prims.size(), alone.size());
  for (std::size_t index = 0; index < alone.size(); ++index) {
    SCOPED_TRACE(index);
    ExpectSame(alone.at(index), apart->prims.at(index).view());
  }
}

// A payload that does not read as a change set is refused read apart too.
TEST(ChangeSetWireTest, AChangeSetCutShortIsRefusedReadApart) {
  const EveryKind every;
  const std::vector<std::byte> payload = Encoded(every.changes);

  const auto apart =
      ReadChangeSetApart(std::span(payload).first(payload.size() - 1));
  ASSERT_FALSE(apart.has_value());
  EXPECT_EQ(apart.error().code(), core::ErrorCode::kOutOfRange);
}

// --- Refusals --------------------------------------------------------------

// A payload cut short, at any byte, is refused: no prefix of a change set
// reads as a smaller one. Each field is a count or a fixed size, so a cut
// leaves some field without the bytes it says follow.
TEST(ChangeSetWireTest, EveryTruncationIsRefused) {
  const Quad quad;
  const Lights lights;
  const Materials materials;
  const Cameras cameras;
  const Removals removals;
  const std::array<Prototype, 1> added = {quad.Whole()};
  const std::array<UpdatedPrototype, 1> updated = {
      {
          {.prototype = quad.Whole(), .changes = ChangeFlags::kPoints},
      },
  };
  ChangeSet changes;
  changes.prototypes = {
      .added = added,
      .updated = updated,
      .removed = removals.prototypes,
  };
  changes.lights.added = std::span(lights.all).last(4);
  changes.materials.added = materials.all;
  changes.cameras.added = std::span(cameras.all).first(1);
  changes.textures = {
      .added = kTextures,
      .updated = {},
      .removed = removals.textures,
  };
  const std::vector<std::byte> payload = Encoded(changes);
  ASSERT_TRUE(ReadChangeSet(payload).has_value());

  for (std::size_t size = 0; size < payload.size(); ++size) {
    const auto read = ReadChangeSet(std::span(payload).first(size));
    ASSERT_FALSE(read.has_value()) << "cut to " << size << " bytes";
    EXPECT_EQ(read.error().code(), core::ErrorCode::kOutOfRange);
  }
}

// A payload with bytes after the change set is refused: they are not part
// of any field, so the coordinator did not write them.
TEST(ChangeSetWireTest, BytesAfterTheChangeSetAreRefused) {
  std::vector<std::byte> payload = Encoded(ChangeSet{});
  payload.push_back(std::byte{0});

  ExpectRefused(payload);
}

// A camera's projection byte above the last projection names none.
TEST(ChangeSetWireTest, AnUnknownEnumeratorIsRefused) {
  const Cameras cameras;
  ChangeSet changes;
  changes.cameras.added = std::span(cameras.all).first(1);
  std::vector<std::byte> payload = Encoded(changes);

  // The projection follows the camera's path.
  payload.at(After(payload, "/World/cam")) = std::byte{2};

  ExpectRefused(payload);
}

// A light's shape index past the seventh shape names no shape.
TEST(ChangeSetWireTest, AnUnknownLightShapeIsRefused) {
  const Lights lights;
  ChangeSet changes;
  changes.lights.added = std::span(lights.all).first(1);
  std::vector<std::byte> payload = Encoded(changes);

  // The shape's index follows the light's path.
  payload.at(After(payload, "/World/bulb")) = std::byte{7};

  ExpectRefused(payload);
}

// A parameter's type index past the fifteenth type names no type.
TEST(ChangeSetWireTest, AnUnknownParameterTypeIsRefused) {
  const Materials materials;
  ChangeSet changes;
  changes.materials.added = std::span(materials.all).first(1);
  std::vector<std::byte> payload = Encoded(changes);

  // The value's index follows the parameter's name.
  payload.at(After(payload, "thin_walled")) = std::byte{15};

  ExpectRefused(payload);
}

// A boolean is 0 or 1; any other byte is not one a writer writes.
TEST(ChangeSetWireTest, ABooleanThatIsNeitherIsRefused) {
  const Materials materials;
  ChangeSet changes;
  changes.materials.added = std::span(materials.all).first(1);
  std::vector<std::byte> payload = Encoded(changes);

  // The boolean follows the parameter's name and its type index, 0.
  payload.at(After(payload, "thin_walled") + 1) = std::byte{2};

  ExpectRefused(payload);
}

// The change flags of an update use six bits; a seventh names no change.
TEST(ChangeSetWireTest, AnUnknownChangeFlagIsRefused) {
  const Quad quad;
  const std::array<UpdatedPrototype, 1> updated = {
      {
          {.prototype = quad.Whole(), .changes = ChangeFlags::kPoints},
      },
  };
  ChangeSet changes;
  changes.prototypes.updated = updated;
  std::vector<std::byte> payload = Encoded(changes);

  // The flags are the update's last byte; after them come thirteen empty
  // arrays and lists, a 64-bit count each: the prototypes removed, then
  // the added, updated and removed of the four other kinds.
  constexpr std::size_t kEmptyAfter = 13 * sizeof(std::uint64_t);
  const std::size_t flags = payload.size() - kEmptyAfter - 1;
  ASSERT_EQ(payload.at(flags), std::byte{1U << 1U});
  payload.at(flags) = std::byte{1U << 6U};

  ExpectRefused(payload);
}

// A dome has one orientation: a payload that gives it none is refused
// rather than read with a made-up one.
TEST(ChangeSetWireTest, ADomeWithoutItsOrientationIsRefused) {
  const Lights lights;
  ChangeSet changes;
  changes.lights.added = std::span(lights.all).subspan(7, 1);
  std::vector<std::byte> payload = Encoded(changes);

  // After the dome's path: its shape index, its texture's byte (0, none)
  // and its format, then the count of its orientation matrices.
  const std::size_t count = After(payload, "/World/ambient") + 3;
  ASSERT_EQ(payload.at(count), std::byte{1});
  payload.at(count) = std::byte{0};

  ExpectRefused(payload);
}

// A string whose length is more than the payload holds is refused before
// it is allocated: a worker never trusts a count the bytes cannot back.
TEST(ChangeSetWireTest, ALengthPastTheEndIsRefused) {
  ChangeSet changes;
  changes.textures.added = std::span(kTextures).subspan(1, 1);
  std::vector<std::byte> payload = Encoded(changes);

  // The file's length, a 64-bit count, comes just before its bytes; make
  // it a terabyte.
  constexpr std::string_view kFile = "/show/tex/sky.exr";
  const std::size_t length =
      After(payload, kFile) - kFile.size() - sizeof(std::uint64_t);
  ASSERT_EQ(payload.at(length), std::byte{kFile.size()});
  payload.at(length + 5) = std::byte{1};

  ExpectRefused(payload);
}

// --- Layout ----------------------------------------------------------------

// A coordinator and its workers may be of two architectures whose
// compilers lay out one struct differently, so no struct crosses as the
// bytes of the object (src/remote/wire.h): a struct put whole, or an array
// of structs, does not compile. These checks fail the build, not a test.

// Whether `WireWriter::Put` takes a T.
template <typename T>
concept Puttable =
    requires(WireWriter& writer, const T& value) { writer.Put(value); };

// Whether `WireReader::Get` gives a T.
template <typename T>
concept Gettable = requires(WireReader& reader) { reader.Get<T>(); };

// Whether `WireWriter::PutArray` takes an array of T.
template <typename T>
concept ArrayPuttable = requires(WireWriter& writer, std::span<const T> items) {
  writer.PutArray(items);
};

// Whether `WireReader::GetArray` gives an array of T.
template <typename T>
concept ArrayGettable = requires(WireReader& reader) { reader.GetArray<T>(); };

static_assert(Puttable<std::uint8_t> && Puttable<std::int32_t> &&
              Puttable<std::uint64_t> && Puttable<float> && Puttable<double> &&
              Puttable<device::Projection> && Puttable<TextureId>);
static_assert(Gettable<std::uint32_t> && Gettable<double> &&
              Gettable<device::Sidedness>);
static_assert(ArrayPuttable<float> && ArrayPuttable<std::uint32_t> &&
              ArrayPuttable<LightId>);
static_assert(ArrayGettable<std::int32_t> && ArrayGettable<MaterialId>);

// A bool's width is the compiler's to choose: it crosses as a byte.
static_assert(!Puttable<bool> && !Gettable<bool>);
// A char is signed on amd64 and unsigned on arm64: one byte, two values.
static_assert(!Puttable<char> && !Gettable<char>);
static_assert(!Puttable<device::Color> && !Gettable<device::Color>);
static_assert(!Puttable<device::IdCounts> && !Gettable<device::IdCounts>);
static_assert(!Puttable<Light::Sphere> && !Gettable<Light::Portal>);
static_assert(!Puttable<std::array<float, 3>> &&
              !Gettable<std::array<double, 2>>);
static_assert(!ArrayPuttable<Float3> && !ArrayGettable<Float3>);
static_assert(!ArrayPuttable<device::Triangle> &&
              !ArrayGettable<device::Triangle>);
static_assert(!ArrayPuttable<device::PassBatch> &&
              !ArrayGettable<device::PassBatch>);

}  // namespace
}  // namespace umbra::remote::internal
