// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Writes the seed corpora of the fuzz targets (see fuzz/fuzz.h): the
// messages a peer really sends, each written by the encoder its parser
// answers, one file per message, into <dir>/<target>/. The fuzz-seeds
// target of fuzz/CMakeLists.txt runs it on fuzz/corpus/; run it
// again when an encoder changes.
//
// 1. mdns_records_fuzzer: the query for kServiceType, and the probe, the
//    announcement and the goodbye of an instance, with TXT strings and two
//    addresses, and of one with neither.
// 2. cluster_connection_fuzzer: what a connection carries from its first
//    byte, recorded through a connection in memory
//    (fuzz/replay_connection.h): each end's greetings, a refusal of
//    another protocol version and one of another build, and a control
//    connection's hello followed by the first messages of a run.
// 3. remote_change_set_fuzzer: an empty change set, and one that adds,
//    updates and removes prims of every kind: a mesh with primvars,
//    instances and emission, a light of each shape, a material with a
//    parameter of each type, a camera and a texture.
//
// Usage: umbra_fuzz_seeds DIR

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <optional>
#include <print>
#include <span>
#include <string_view>
#include <vector>

#include "change_set_wire.h"
#include "fuzz.h"
#include "handshake.h"
#include "replay_connection.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/mdns/records.h"
#include "wire.h"

namespace umbra::fuzz {
namespace {

using cluster::ConnectionRole;
using cluster::Greeting;
using cluster::MessageKind;

// Writes `bytes` to the file `name` of `dir`, which exists.
void WriteSeed(const std::filesystem::path& dir, std::string_view name,
               std::span<const std::byte> bytes) {
  std::ofstream file(dir / name, std::ios::binary | std::ios::trunc);
  // SAFETY: an ofstream writes chars; the view covers the same bytes.
  UMBRA_UNSAFE_BUFFER_BEGIN
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an ofstream
  // takes the bytes as chars, which may alias any object.
  file.write(reinterpret_cast<const char*>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
  UMBRA_UNSAFE_BUFFER_END
  Require(file.good(), "a seed is written whole");
}

// The value of `encoded`, which must have been encoded.
template <typename T>
const T& Encoded(const std::expected<T, core::Error>& encoded) {
  Require(encoded.has_value(), "a seed encodes");
  return *encoded;
}

// Writes the mDNS messages into `dir`.
void WriteMdnsSeeds(const std::filesystem::path& dir) {
  using ext::mdns::Instance;
  const Instance full{
      .name = "render-01",
      .host = "render-01",
      .port = 7300,
      .addresses = {{.octets = {10, 0, 0, 5}}, {.octets = {192, 168, 1, 7}}},
      .txt = {{.key = "version", .value = "2"}, {.key = "gpu", .value = ""}},
  };
  const Instance bare{
      .name = "worker",
      .host = "node",
      .port = 1,
      .addresses = {},
      .txt = {},
  };
  WriteSeed(dir, "query", Encoded(ext::mdns::EncodeQuery()));
  WriteSeed(dir, "probe", Encoded(ext::mdns::EncodeProbe(full)));
  WriteSeed(dir, "announcement", Encoded(ext::mdns::EncodeAnnouncement(full)));
  WriteSeed(dir, "goodbye", Encoded(ext::mdns::EncodeGoodbye(full)));
  WriteSeed(dir, "bare-probe", Encoded(ext::mdns::EncodeProbe(bare)));
  WriteSeed(dir, "bare-announcement",
            Encoded(ext::mdns::EncodeAnnouncement(bare)));
}

// Sends `greeting` as a message of `kind`, kHello or kWelcome, framed as
// the handshake frames it, on `connection`, which records it.
void Greet(ReplayConnection& connection, MessageKind kind,
           const Greeting& greeting) {
  Require(cluster::SendGreeting(connection, kind, greeting).has_value(),
          "a greeting is sent");
}

// Writes a message of `kind` with `payload` into `connection`.
void Send(ReplayConnection& connection, MessageKind kind,
          std::span<const std::byte> payload = {}) {
  Require(connection.Send(kind, payload).has_value(), "a message is sent");
}

// Writes into `dir` the stream `connection` recorded, as `name`.
void WriteStream(const std::filesystem::path& dir, std::string_view name,
                 const ReplayConnection& connection) {
  WriteSeed(dir, name, connection.sent());
}

// Writes the streams of a connection into `dir`.
void WriteClusterSeeds(const std::filesystem::path& dir) {
  constexpr std::uint32_t kVersion = cluster::kProtocolVersion;
  const cluster::Build build = RecordedBuild();
  const std::array<std::byte, 8> small{};
  struct Stream {
    std::string_view name;
    MessageKind kind;
    Greeting greeting;
  };
  for (const Stream& stream : {
           Stream{"hello-control",
                  MessageKind::kHello,
                  {.version = kVersion,
                   .role = ConnectionRole::kControl,
                   .session = 0,
                   .build = build}},
           Stream{"hello-data",
                  MessageKind::kHello,
                  {.version = kVersion,
                   .role = ConnectionRole::kData,
                   .session = 1,
                   .build = build}},
           Stream{"welcome-control",
                  MessageKind::kWelcome,
                  {.version = kVersion,
                   .role = ConnectionRole::kControl,
                   .session = 1,
                   .build = build}},
           Stream{"welcome-data",
                  MessageKind::kWelcome,
                  {.version = kVersion,
                   .role = ConnectionRole::kData,
                   .session = 1,
                   .build = build}},
           Stream{"refusal",
                  MessageKind::kWelcome,
                  {.version = kVersion + 1,
                   .role = ConnectionRole::kControl,
                   .session = 0,
                   .build = build}},
           Stream{"refusal-build",
                  MessageKind::kWelcome,
                  {.version = kVersion,
                   .role = ConnectionRole::kControl,
                   .session = 0,
                   .build = {.version = build.version, .commit = "another"}}},
       }) {
    ReplayConnection connection;
    Greet(connection, stream.kind, stream.greeting);
    WriteStream(dir, stream.name, connection);
  }
  ReplayConnection run;
  Greet(run, MessageKind::kHello,
        {.version = kVersion,
         .role = ConnectionRole::kControl,
         .session = 0,
         .build = build});
  Send(run, MessageKind::kJoin, small);
  Send(run, MessageKind::kHeartbeat);
  Send(run, MessageKind::kBlockRequest, small);
  Send(run, MessageKind::kCommitted, small);
  Send(run, MessageKind::kFilm, small);
  Send(run, MessageKind::kLeave, small);
  Send(run, MessageKind::kEnd);
  WriteStream(dir, "control-run", run);
}

// The bytes WriteChangeSet writes for `changes`, joined.
std::vector<std::byte> ChangeSetBytes(const device::ChangeSet& changes) {
  remote::internal::WireWriter writer;
  remote::internal::WriteChangeSet(changes, writer);
  std::vector<std::byte> bytes;
  for (const std::span<const std::byte> part : writer.parts()) {
    bytes.insert(bytes.end(), part.begin(), part.end());
  }
  return bytes;
}

// The arrays a mesh's views point into: one triangle, its corner normals
// and a primvar of each rate.
struct MeshData {
  // The triangle's corners, in object space.
  std::array<device::Float3, 3> corners{{
      {.value = Imath::V3f(0.0F, 0.0F, 0.0F)},
      {.value = Imath::V3f(1.0F, 0.0F, 0.0F)},
      {.value = Imath::V3f(0.0F, 1.0F, 0.0F)},
  }};
  // One time sample of the corners.
  std::array<std::span<const device::Float3>, 1> points{corners};
  // The triangle, by its corners' indices.
  std::array<device::Triangle, 1> triangles{{{0, 1, 2}}};
  // The source face of each triangle: the one face, 0.
  std::array<std::uint32_t, 1> faces{0};
  // The corner count of each source face: a triangle's 3.
  std::array<std::uint32_t, 1> counts{3};
  // A normal per vertex, +z.
  std::array<float, 9> normals{0, 0, 1, 0, 0, 1, 0, 0, 1};
  // The values of an integer primvar: one value, shared by every corner.
  std::array<std::int32_t, 1> integers{7};
  // The index into integers of each of the triangle's corners.
  std::array<std::uint32_t, 3> indices{0, 0, 0};
  // The primvars beyond the normals.
  std::array<device::Primvar, 1> primvars{{{
      .name = "id",
      .rate = device::PrimvarRate::kPerCorner,
      .components = 1,
      .floats = {},
      .integers = integers,
      .indices = indices,
  }}};
  // The placement of the one instance, the identity.
  std::array<Imath::M44d, 1> placement{Imath::M44d()};
  // The one instance.
  std::array<device::Instance, 1> instances{
      {{.object_to_world = placement, .primvars = {}}}};
  // The materials the mesh binds, by id.
  std::array<device::MaterialId, 1> materials{device::MaterialId{1}};
  // The index into materials of each triangle's material.
  std::array<std::uint32_t, 1> triangle_materials{0};
};

// The emissive mesh of `data`.
device::Prototype Mesh(const MeshData& data) {
  return {
      .id = device::PrototypeId{1},
      .path = "/World/Mesh",
      .points = data.points,
      .triangles = data.triangles,
      .source_faces = data.faces,
      .face_vertex_counts = data.counts,
      .normals = {.name = "normals",
                  .rate = device::PrimvarRate::kPerVertex,
                  .components = 3,
                  .floats = data.normals,
                  .integers = {},
                  .indices = {}},
      .primvars = data.primvars,
      .sidedness = device::Sidedness::kDoubleSided,
      .materials = data.materials,
      .triangle_materials = data.triangle_materials,
      .instances = data.instances,
      .emission = device::Emission{.color_temperature = 6500.0F},
  };
}

// The arrays the lights' views point into.
struct LightData {
  // The angles and candelas of an IES profile, one sample each.
  std::array<float, 1> ies{1.0F};
  // The portals of the dome light.
  std::array<device::LightId, 1> portals{device::LightId{7}};
  // The tilt factors of the sphere light.
  std::array<float, 2> tilt{1.0F, 0.5F};
};

// A light of each shape, from `data`, each placed by `instances`; the
// sphere also carries a colour temperature, an IES profile and tilt
// factors.
std::vector<device::Light> Lights(const LightData& data,
                                  std::span<const device::Instance> instances) {
  using device::Light;
  const std::array<Light::Shape, 7> shapes = {
      Light::Sphere{.radius = 0.5},
      Light::Rect{.width = 1.0, .height = 2.0, .texture = device::TextureId{1}},
      Light::Disk{.radius = 1.0},
      Light::Cylinder{.length = 2.0, .radius = 0.25},
      Light::Distant{.angle = 0.53},
      Light::Dome{.texture = device::TextureId{1},
                  .format = device::DomeTextureFormat::kLatlong,
                  .orientation = Imath::M44d(),
                  .portals = data.portals},
      Light::Portal{.width = 1.0, .height = 1.0},
  };
  std::vector<Light> lights;
  std::uint32_t next_id = 1;
  for (const Light::Shape& shape : shapes) {
    lights.push_back({
        .id = device::LightId{next_id++},
        .path = "/World/Light",
        .shape = shape,
        .intensity = 1.0F,
        .exposure = 0.0F,
        .normalization = device::Normalization::kNormalized,
        .color = {.rgb = {1.0F, 1.0F, 1.0F}},
        .color_temperature = std::nullopt,
        .cone_angle = 90.0F,
        .ies_profile = std::nullopt,
        .instances = instances,
        .tilt_factors = {},
    });
  }
  lights.front().color_temperature = 3200.0F;
  lights.front().ies_profile = device::IesProfile{
      .vertical_angles = data.ies,
      .horizontal_angles = data.ies,
      .candelas = data.ies,
      .power = 100.0F,
  };
  lights.front().tilt_factors = data.tilt;
  return lights;
}

// The arrays a material's views point into: a parameter of each type.
struct MaterialData {
  // The value of the array-of-ints parameter.
  std::array<std::int32_t, 2> ints{1, 2};
  // The value of the array-of-floats parameter.
  std::array<float, 2> floats{0.5F, 0.25F};
  // The value of the array-of-strings parameter.
  std::array<std::string_view, 2> strings{"a", "b"};
  // A parameter of each alternative of ParameterValue.
  std::array<device::Parameter, 15> parameters{{
      {.name = "bool", .value = true},
      {.name = "int", .value = std::int32_t{3}},
      {.name = "float", .value = 0.5F},
      {.name = "float2", .value = std::array<float, 2>{1, 2}},
      {.name = "float3", .value = std::array<float, 3>{1, 2, 3}},
      {.name = "float4", .value = std::array<float, 4>{1, 2, 3, 4}},
      {.name = "float9", .value = std::array<float, 9>{}},
      {.name = "float16", .value = std::array<float, 16>{}},
      {.name = "color", .value = device::Color{.rgb = {0.8F, 0.8F, 0.8F}}},
      {.name = "color_alpha", .value = device::ColorAlpha{}},
      {.name = "string", .value = std::string_view("srgb_texture")},
      {.name = "texture", .value = device::TextureId{1}},
      {.name = "ints", .value = std::span<const std::int32_t>(ints)},
      {.name = "floats", .value = std::span<const float>(floats)},
      {.name = "strings", .value = std::span<const std::string_view>(strings)},
  }};
  // The connection of the surface's base color to the texture's output.
  std::array<device::Connection, 1> connections{
      {{.input = "base_color", .node = 1, .output = "out"}}};
  // The surface, and the texture that feeds it.
  std::array<device::MaterialNode, 2> nodes{{
      {.name = "surface",
       .kind = device::ShaderKind::kMaterialX,
       .shader = "ND_standard_surface_surfaceshader",
       .parameters = parameters,
       .connections = connections},
      {.name = "texture",
       .kind = device::ShaderKind::kOsl,
       .shader = "image",
       .parameters = {},
       .connections = {}},
  }};
};

// Writes the change sets into `dir`.
void WriteRemoteSeeds(const std::filesystem::path& dir) {
  WriteSeed(dir, "empty", ChangeSetBytes({}));
  const MeshData mesh_data;
  const std::array<device::Prototype, 1> meshes{Mesh(mesh_data)};
  const std::array<device::UpdatedPrototype, 1> updated{{{
      .prototype = meshes.front(),
      .changes = device::ChangeFlags::kPoints | device::ChangeFlags::kEmission,
  }}};
  const std::array<device::PrototypeId, 1> removed_prototypes{
      device::PrototypeId{2}};
  const LightData light_data;
  const std::vector<device::Light> lights =
      Lights(light_data, mesh_data.instances);
  const MaterialData material_data;
  const std::array<device::MaterialNetwork, 1> materials{{{
      .id = device::MaterialId{1},
      .path = "/World/Material",
      .nodes = material_data.nodes,
      .surface = {.node = 0, .name = "out"},
  }}};
  const std::array<device::Camera, 1> cameras{{{
      .id = device::CameraId{1},
      .path = "/World/Camera",
      .camera_to_world = mesh_data.placement,
      .focal_length = 50.0,
      .aperture = {36.0, 24.0},
      .clipping_range = {0.1, 1000.0},
      .f_stop = 2.8,
      .focus_distance = 5.0,
  }}};
  const std::array<device::Texture, 1> textures{{{
      .id = device::TextureId{1},
      .file = "textures/sky.exr",
      .color_space = "lin_rec709_scene",
  }}};
  const device::ChangeSet scene{
      .ids = {.prototypes = 3,
              .lights = 8,
              .materials = 2,
              .cameras = 2,
              .textures = 2},
      .prototypes = {.added = meshes,
                     .updated = updated,
                     .removed = removed_prototypes},
      .lights = {.added = lights, .updated = {}, .removed = {}},
      .materials = {.added = materials, .updated = {}, .removed = {}},
      .cameras = {.added = cameras, .updated = {}, .removed = {}},
      .textures = {.added = textures, .updated = {}, .removed = {}},
  };
  WriteSeed(dir, "scene", ChangeSetBytes(scene));
}

// Writes the corpus of `target` into `root`/`target` with `write`.
void WriteCorpus(const std::filesystem::path& root, std::string_view target,
                 void (*write)(const std::filesystem::path&)) {
  const std::filesystem::path dir = root / target;
  std::filesystem::create_directories(dir);
  write(dir);
}

}  // namespace
}  // namespace umbra::fuzz

// Writes the corpora into the directory of the first argument.
int main(int argc, char** argv) {
  // SAFETY: the C runtime passes argc arguments in argv.
  UMBRA_UNSAFE_BUFFER_BEGIN
  const std::span<const char* const> args(argv, static_cast<std::size_t>(argc));
  UMBRA_UNSAFE_BUFFER_END
  if (args.size() != 2) {
    std::println(stderr, "usage: umbra_fuzz_seeds DIR");
    return 2;
  }
  const std::filesystem::path root = args.back();
  umbra::fuzz::WriteCorpus(root, "mdns_records_fuzzer",
                           umbra::fuzz::WriteMdnsSeeds);
  umbra::fuzz::WriteCorpus(root, "cluster_connection_fuzzer",
                           umbra::fuzz::WriteClusterSeeds);
  umbra::fuzz::WriteCorpus(root, "remote_change_set_fuzzer",
                           umbra::fuzz::WriteRemoteSeeds);
  return 0;
}
