// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a device builds its render data from, as the render delegate hands it
// over at a commit (docs/adr/0013-devices-render-from-their-own-memory.md):
// views of plain data, spans and string views into the host copies of the
// prims, valid only during the commit. They own nothing and hold no OpenUSD
// type. Each device copies what they show into its own memory before the
// commit ends, and renders from that copy alone. This file fixes the units
// and conventions every device reads render data in.
//
// Lengths are in meters. A USD stage measures lengths in units of its own
// choosing; the render delegate scales every length by the stage's
// metersPerUnit as it syncs (see src/delegate/meters.h), so that a light's
// radius, a camera's focal length and a mesh's points agree whatever the
// stage's unit. Angles are in degrees where UsdLux gives them in degrees
// (a light's cone angle, a distant light's angle) and in radians elsewhere
// (an IES profile's angles). Times are relative to the frame: the shutter
// runs from its open to its close, and a prim that moves gives one value
// per motion sample, equally spaced over the shutter (see
// src/delegate/motion.h).
//
// Colors are in ACEScg, the reference color space: linear RGB on the AP1
// primaries with the D60 white point, in which the renderer works and
// which the spectral uplift turns into spectra
// (docs/adr/0007-spectral-rendering-from-acescg.md; see
// include/umbra/ext/ocio/ocio.h). Emission is a luminance in nits, cd/m²
// (see src/delegate/light.h for the units of light). Materials are neutral
// networks (docs/adr/0008-materials-cross-as-neutral-networks.md).
//
// Transforms are Imath's M44d, affine and for row vectors: a point p, a row
// [p 1], maps to [p 1]·M, so the translation, in meters, is the last row and
// a chain of transforms reads left to right, object-to-world = local ·
// parent (see include/umbra/device/transforms.h for the mathematics;
// docs/adr/0019-imath-is-the-math-framework.md).
//
// The layout is a structure of arrays: each attribute is one array, read in
// place by the ray-tracing libraries. Points are Float3 elements at a
// 16-byte stride, one array per motion sample, and triangles three uint32
// indices each. Every numeric array starts at a multiple of
// kBufferAlignment, 16 bytes, the alignment of a 128-bit vector load, so
// that Embree takes it as a shared buffer and OptiX as a vertex or index
// buffer with no conversion (see src/delegate/host_copy.h for how the host
// copies guarantee it).
//
// Each struct lists its members beside its definition, for the code that
// walks every member of a prim, the wire and the change set check's digest
// among them (see include/umbra/device/members.h).

#ifndef UMBRA_DEVICE_RENDER_DATA_H_
#define UMBRA_DEVICE_RENDER_DATA_H_

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <variant>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// The alignment, in bytes, of the first element of every numeric array a
// view points to: that of a 128-bit vector load, which Embree and OptiX
// need to read the array in place.
inline constexpr std::size_t kBufferAlignment = 16;

// A prim's id: a dense integer per kind, from 0 up, which the render
// delegate assigns and which is the same on every device. Render data
// refers to prims by it, and a device indexes its tables with it. Each kind
// has a type of its own, so that one kind's id cannot stand for another's.
//
// The id of a Prototype.
enum class PrototypeId : std::uint32_t {};
// The id of a Light.
enum class LightId : std::uint32_t {};
// The id of a MaterialNetwork.
enum class MaterialId : std::uint32_t {};
// The id of a Camera.
enum class CameraId : std::uint32_t {};
// The id of a Texture.
enum class TextureId : std::uint32_t {};

// Any of the ids above: what names a prim, rather than a value of one. What
// walks the members of a prim (include/umbra/device/members.h) tells by it
// a reference to another prim from a number.
template <typename T>
concept PrimId = std::same_as<T, PrototypeId> || std::same_as<T, LightId> ||
                 std::same_as<T, MaterialId> || std::same_as<T, CameraId> ||
                 std::same_as<T, TextureId>;

// A point or a vector, at a 16-byte stride, as Embree and OptiX read it:
// its value, then a float of padding.
struct alignas(16) Float3 {
  // The point, in meters, or the vector, in the space of its array.
  Imath::V3f value{0.0F};
  // Unread; 0, so that two equal points compare equal byte for byte.
  float padding = 0.0F;
};
static_assert(sizeof(Float3) == 16);
static_assert(offsetof(Float3, value) == 0);
static_assert(offsetof(Float3, padding) == 3 * sizeof(float));

// The members of a point, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Float3& point) {
  const auto& [value, padding] = point;
  return std::tie(value, padding);
}

// A triangle, as the indices of its three points into its mesh's points,
// in counterclockwise order seen from its front.
using Triangle = std::array<std::uint32_t, 3>;

// How a camera projects the world onto its aperture (see
// include/umbra/device/camera_rays.h for the camera model).
enum class Projection : std::uint8_t {
  // Through a center: rays fan out from the lens, and farther things look
  // smaller.
  kPerspective,
  // Along the camera's axis: rays are parallel, and size does not change
  // with distance.
  kOrthographic,
};

// How the values of a primvar map onto the triangles of a mesh (see
// src/delegate/mesh.h for the interpolation rates and triangulation).
enum class PrimvarRate : std::uint8_t {
  // One value, or one array, for the whole mesh.
  kConstant,
  // One value per source face, which each of its triangles takes.
  kPerFace,
  // One value per point, interpolated across each triangle.
  kPerVertex,
  // One value per triangle corner, through Primvar::indices, interpolated
  // across each triangle; corners that share a value share its index.
  kPerCorner,
};

// Values given per point, per face, per corner or for the whole mesh: a
// mesh's normals, one of its primvars, or one of an instance's.
struct Primvar {
  // Its name on the prim, without the "primvars:" namespace ("st",
  // "displayColor").
  std::string_view name;
  // How its values map onto the triangles.
  PrimvarRate rate = PrimvarRate::kConstant;
  // The components of each value: 1, 2, 3, 4, or 16 for a 4x4 matrix,
  // row-major.
  std::uint32_t components = 1;
  // The values, `components` numbers each, one after another: in `floats`,
  // or in `integers` for a primvar of integers. The other is empty.
  std::span<const float> floats;
  // See floats.
  std::span<const std::int32_t> integers;
  // kPerCorner only: three per triangle, in the triangle's order, each the
  // index of a value.
  std::span<const std::uint32_t> indices;

  // The number of values: the length of whichever of floats and integers
  // is not empty, over `components`. Cheap.
  [[nodiscard]] std::size_t Count() const;
};

// The members of a primvar, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Primvar& primvar) {
  const auto& [name, rate, components, floats, integers, indices] = primvar;
  return std::tie(name, rate, components, floats, integers, indices);
}

// A placement of a prototype or of a light. Every light lights it, and it
// casts shadows from every light (docs/adr/0009-lights-light-everything.md).
struct Instance {
  // The object-to-world transform, one per motion sample: more than one only
  // when it moves.
  std::span<const Imath::M44d> object_to_world;
  // Its own primvars, constant, one value each: they take the place of the
  // prototype's of the same name.
  std::span<const Primvar> primvars;
};

// The members of an instance, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Instance& instance) {
  const auto& [object_to_world, primvars] = instance;
  return std::tie(object_to_world, primvars);
}

// Whether the back of a mesh's triangles is seen.
enum class Sidedness : std::uint8_t {
  // Only from their front, the side their geometric normal points to: a
  // ray that meets a triangle from behind passes through it.
  kSingleSided,
  // From both sides.
  kDoubleSided,
};

// A color, in ACEScg, the reference color space. It has no spectral kind:
// what reads it gives it one
// (docs/adr/0007-spectral-rendering-from-acescg.md).
struct Color {
  // Its linear red, green and blue on ACEScg's AP1 primaries, unbounded.
  std::array<float, 3> rgb{};
};

// The members of a color, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Color& color) {
  const auto& [rgb] = color;
  return std::tie(rgb);
}

// Whether a light's emission is divided by its size, so that its power does
// not change with it: by the world-space area of an area light or of
// each instance of an emissive mesh, by the solid angle of a distant light.
enum class Normalization : std::uint8_t {
  // The emission is a luminance as given: a larger light emits more power.
  kUnnormalized,
  // The emission is divided by the light's area or solid angle: its power
  // stays the same whatever its size.
  kNormalized,
};

// The light a mesh's surface emits, authored by UsdLux's MeshLightAPI, as a
// Light's emission is: every instance of the mesh emits alike.
struct Emission {
  // Its luminance, in nits (cd/m²), before its color: L = intensity ·
  // 2ᴱ, E the exposure below (see src/delegate/light.h).
  float intensity = 1.0F;
  // The power of 2 that scales intensity, in stops: +1 doubles the light.
  float exposure = 0.0F;
  // Whether the emission is divided by the world-space area of each
  // instance.
  Normalization normalization = Normalization::kUnnormalized;
  // The color it emits, of the illuminant kind
  // (docs/adr/0007-spectral-rendering-from-acescg.md).
  Color color{.rgb = {1.0F, 1.0F, 1.0F}};
  // The temperature, in kelvin, of the blackbody whose spectrum, normalized
  // so that 6500 K is white, multiplies its color; none for its color alone.
  // It is never turned into RGB.
  std::optional<float> color_temperature;
};

// The members of an emission, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Emission& emission) {
  const auto& [intensity, exposure, normalization, color, color_temperature] =
      emission;
  return std::tie(intensity, exposure, normalization, color, color_temperature);
}

// A triangle mesh, held once, in its object space, with the instances that
// place it: one for a mesh that is not instanced, and one for each instance
// of every instancer above it, nested instancers flattened. Its triangles
// are all wound counterclockwise as seen from their front, the side their
// geometric normal points to by the right-hand rule.
struct Prototype {
  // Its id among the prototypes.
  PrototypeId id{};
  // The path of its prim ("/World/Car/Body").
  std::string_view path;
  // The positions of its points, in meters in its object space, one array
  // per motion sample, each as long as the others: more than one only when
  // they move.
  std::span<const std::span<const Float3>> points;
  // Its triangles, indices into each array of points.
  std::span<const Triangle> triangles;
  // The source face of each triangle: an index into face_vertex_counts.
  std::span<const std::uint32_t> source_faces;
  // The number of vertices of each of the mesh's original polygons, in
  // order, holes included.
  std::span<const std::uint32_t> face_vertex_counts;
  // Unit normals, three components, at any rate but kConstant.
  Primvar normals;
  // Its other primvars, by name.
  std::span<const Primvar> primvars;
  // Whether rays see the back of its triangles.
  Sidedness sidedness = Sidedness::kSingleSided;
  // Its materials: its own first, then those of its GeomSubsets bound to
  // one.
  std::span<const MaterialId> materials;
  // The material of each triangle, an index into `materials`; empty when
  // every triangle has materials[0].
  std::span<const std::uint32_t> triangle_materials;
  // At least one.
  std::span<const Instance> instances;
  // The light its surface emits; none for a mesh that is not a mesh light.
  std::optional<Emission> emission;
};

// The members of a prototype, in order (see include/umbra/device/members.h).
// NOLINTNEXTLINE(readability-function-size): a name per member, thirteen.
[[nodiscard]] inline auto Members(const Prototype& prototype) {
  const auto& [id, path, points, triangles, source_faces, face_vertex_counts,
               normals, primvars, sidedness, materials, triangle_materials,
               instances, emission] = prototype;
  return std::tie(id, path, points, triangles, source_faces, face_vertex_counts,
                  normals, primvars, sidedness, materials, triangle_materials,
                  instances, emission);
}

// A texture, read by materials and lights, which the renderer converts to
// ACEScg as it reads its texels.
struct Texture {
  // Its id among the textures.
  TextureId id{};
  // The absolute path of its file; a UDIM set keeps its "<UDIM>" token
  // ("/show/tex/body.<UDIM>.exr").
  std::string_view file;
  // The color space of its texels, by its name in the OpenColorIO config
  // ("sRGB Encoded Rec.709 (sRGB)", "Raw").
  std::string_view color_space;
};

// The members of a texture, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Texture& texture) {
  const auto& [id, file, color_space] = texture;
  return std::tie(id, file, color_space);
}

// A color with an alpha, which is not converted.
struct ColorAlpha {
  // Its linear red, green and blue, in ACEScg.
  std::array<float, 3> rgb{};
  // Its coverage, from 0, transparent, to 1, opaque.
  float alpha = 1.0F;
};

// The members of a color with an alpha, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const ColorAlpha& color) {
  const auto& [rgb, alpha] = color;
  return std::tie(rgb, alpha);
}

// The value of a parameter: a vector or a point of N components is an
// std::array of N, a 3x3 or 4x4 matrix one of 9 or 16, row-major.
using ParameterValue =
    std::variant<bool, std::int32_t, float, std::array<float, 2>,
                 std::array<float, 3>, std::array<float, 4>,
                 std::array<float, 9>, std::array<float, 16>, Color, ColorAlpha,
                 std::string_view, TextureId, std::span<const std::int32_t>,
                 std::span<const float>, std::span<const std::string_view>>;

// The value a node gives one of its inputs.
struct Parameter {
  // The input's name, as its nodedef or shader declares it ("base_color").
  std::string_view name;
  // Its value, of the input's type.
  ParameterValue value;
};

// The members of a parameter, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Parameter& parameter) {
  const auto& [name, value] = parameter;
  return std::tie(name, value);
}

// An input of a node connected to the output of another node.
struct Connection {
  // The input it feeds.
  std::string_view input;
  // The node it comes from: an index into MaterialNetwork::nodes.
  std::uint32_t node = 0;
  // The output of that node ("out", "rgb").
  std::string_view output;
};

// The members of a connection, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Connection& connection) {
  const auto& [input, node, output] = connection;
  return std::tie(input, node, output);
}

// What a node of a material network runs.
enum class ShaderKind : std::uint8_t {
  // A MaterialX nodedef, UsdPreviewSurface's among them.
  kMaterialX,
  // A compiled OSL shader.
  kOsl,
};

// A node of a material network.
struct MaterialNode {
  // Its name within the network, unique ("Texture").
  std::string_view name;
  // Whether `shader` names a MaterialX nodedef or an OSL shader.
  ShaderKind kind = ShaderKind::kMaterialX;
  // The MaterialX nodedef id ("ND_standard_surface_surfaceshader"), or the
  // absolute path of the .oso shader.
  std::string_view shader;
  // The values of its inputs that are not connected; the inputs it does not
  // give take their default.
  std::span<const Parameter> parameters;
  // Its connected inputs.
  std::span<const Connection> connections;
};

// The members of a node, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const MaterialNode& node) {
  const auto& [name, kind, shader, parameters, connections] = node;
  return std::tie(name, kind, shader, parameters, connections);
}

// The output of a node.
struct NodeOutput {
  // An index into MaterialNetwork::nodes.
  std::uint32_t node = 0;
  // Its name ("out", "surface").
  std::string_view name;
};

// The members of a node's output, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const NodeOutput& output) {
  const auto& [node, name] = output;
  return std::tie(node, name);
}

// A material, as a network of nodes, with no shader code
// (docs/adr/0008-materials-cross-as-neutral-networks.md).
struct MaterialNetwork {
  // Its id among the materials.
  MaterialId id{};
  // The path of its prim ("/World/Looks/Car"), or the name of a material of
  // umbra's ("fallback").
  std::string_view path;
  // Its nodes, which Connection and NodeOutput refer to by index.
  std::span<const MaterialNode> nodes;
  // The output its surface is.
  NodeOutput surface;
};

// The members of a material, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const MaterialNetwork& material) {
  const auto& [id, path, nodes, surface] = material;
  return std::tie(id, path, nodes, surface);
}

// How the texture of a dome light maps onto the directions around it.
enum class DomeTextureFormat : std::uint8_t {
  // As the file tells, latlong when it tells nothing.
  kAutomatic,
  // Longitude across, latitude down, as OpenEXR defines it.
  kLatlong,
  // An image of the environment reflected in a sphere, seen orthographically.
  kMirroredBall,
  // As kMirroredBall, with the radius proportional to the angle.
  kAngular,
  // The six faces of a cube, as a vertical cross.
  kCubeMapVerticalCross,
};

// An IES profile (IESNA LM-63), in type C photometry, symmetries unfolded:
// the luminous intensity a light emits in each direction, sampled over a
// grid of vertical and horizontal angles, as the file measures it.
struct IesProfile {
  // The vertical angles, in radians, ascending, within 0 and π: 0 is the
  // profile's nadir.
  std::span<const float> vertical_angles;
  // The horizontal angles, in radians, ascending, within 0 and 2π.
  std::span<const float> horizontal_angles;
  // The intensity, in candelas, at each angle: as many as vertical angles
  // for each horizontal angle, one horizontal angle after another.
  std::span<const float> candelas;
  // Its power: its mean intensity, in candelas, over the sphere, or over the
  // hemisphere when its vertical angles span about 90 degrees or less.
  float power = 0.0F;
  // kNormalized: what it gives is divided by its power, so that it shapes
  // the light's emission and keeps its power (shaping:ies:normalize). The
  // candelas are held as measured either way.
  Normalization normalization = Normalization::kUnnormalized;
};

// The members of an IES profile, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const IesProfile& profile) {
  const auto& [vertical_angles, horizontal_angles, candelas, power,
               normalization] = profile;
  return std::tie(vertical_angles, horizontal_angles, candelas, power,
                  normalization);
}

// A light, an emitter of one of six shapes or a portal, placed by its
// instances. Every light lights every instance and is seen by camera rays
// (docs/adr/0009-lights-light-everything.md); it has no artistic control
// without a physical counterpart (docs/adr/0010-lights-are-physical.md). A
// portal keeps the default emission.
struct Light {
  // A sphere, around its origin, that emits outwards from its whole
  // surface (see include/umbra/device/light_shapes.h for how rays meet the
  // shapes).
  struct Sphere {
    // In meters.
    double radius = 0.0;
  };
  // A rectangle in its XY plane, centered on its origin, that emits towards
  // its -Z axis, with the texture that colors it, if any.
  struct Rect {
    // Along X, in meters.
    double width = 0.0;
    // Along Y, in meters.
    double height = 0.0;
    // The texture across it, which multiplies its color; none for a
    // uniform color.
    std::optional<TextureId> texture;
  };
  // A disk in its XY plane, centered on its origin, that emits towards its
  // -Z axis.
  struct Disk {
    // In meters.
    double radius = 0.0;
  };
  // A cylinder along its X axis, centered on its origin, without caps, that
  // emits outwards from its side.
  struct Cylinder {
    // Along X, from one end to the other, in meters.
    double length = 0.0;
    // In meters.
    double radius = 0.0;
  };
  // A light infinitely far away, towards its +Z axis, that shines towards
  // -Z, such as the sun.
  struct Distant {
    // The diameter of the disk it subtends, in degrees: 0.53 for the sun
    // seen from the Earth; 0 for parallel light, which casts hard shadows.
    double angle = 0.0;
  };
  // The environment, infinitely far away, colored by its texture if any.
  struct Dome {
    // The image of the environment; none for a uniform color.
    std::optional<TextureId> texture;
    // How the texture maps onto the directions around the dome.
    DomeTextureFormat format = DomeTextureFormat::kAutomatic;
    // The rotation from the dome's own frame, where its top pole is +Y and
    // its texture maps as its format says, to the light's space: the
    // alignment of its pole with the stage's up axis, when the stage asks
    // for it.
    Imath::M44d orientation;
    // The portals that guide its sampling: lights the device holds, whose
    // shape is a Portal.
    std::span<const LightId> portals;
  };
  // An opening, such as a window, through which the domes whose portals
  // hold it shine: a rectangle in its XY plane, centered on its origin,
  // that transmits towards its -Z axis. It only guides their sampling, and
  // emits nothing.
  struct Portal {
    // Along X, in meters.
    double width = 0.0;
    // Along Y, in meters.
    double height = 0.0;
  };
  // Its shape and the sizes of that shape, in the light's own space.
  using Shape =
      std::variant<Sphere, Rect, Disk, Cylinder, Distant, Dome, Portal>;

  // Its id among the lights.
  LightId id{};
  // The path of its prim ("/World/key").
  std::string_view path;
  // Its shape, in meters.
  Shape shape;
  // Its luminance, in nits (cd/m²), before its color: L = intensity ·
  // 2ᴱ, E the exposure below (see src/delegate/light.h).
  float intensity = 1.0F;
  // The power of 2 that scales intensity, in stops: +1 doubles the light.
  float exposure = 0.0F;
  // Whether the emission is divided by the light's world-space area, or by
  // the solid angle of a distant light.
  Normalization normalization = Normalization::kUnnormalized;
  // The color it emits, of the illuminant kind
  // (docs/adr/0007-spectral-rendering-from-acescg.md).
  Color color{.rgb = {1.0F, 1.0F, 1.0F}};
  // The temperature, in kelvin, of the blackbody whose spectrum, normalized
  // so that 6500 K is white, multiplies its color; none for its color alone.
  // It is never turned into RGB.
  std::optional<float> color_temperature;
  // The half-angle, in degrees, of the cone around its -Z axis outside which
  // it emits nothing, from 0 to 180; 180 for no cone.
  float cone_angle = 180.0F;
  // The IES profile that shapes its emission, if any.
  std::optional<IesProfile> ies_profile;
  // Its placements, light-to-world, without primvars: at least one.
  std::span<const Instance> instances;
  // The tilt factor of each instance, in the order of `instances`: how its
  // IES profile's TILT data scales its emission at the inclination it is
  // mounted at, applied whether or not the profile is normalized. 1 when it
  // has no IES profile, or the profile has no TILT data.
  std::span<const float> tilt_factors;
};

// The members of a sphere light's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Sphere& sphere) {
  const auto& [radius] = sphere;
  return std::tie(radius);
}

// The members of a rect light's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Rect& rect) {
  const auto& [width, height, texture] = rect;
  return std::tie(width, height, texture);
}

// The members of a disk light's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Disk& disk) {
  const auto& [radius] = disk;
  return std::tie(radius);
}

// The members of a cylinder light's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Cylinder& cylinder) {
  const auto& [length, radius] = cylinder;
  return std::tie(length, radius);
}

// The members of a distant light's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Distant& distant) {
  const auto& [angle] = distant;
  return std::tie(angle);
}

// The members of a dome light's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Dome& dome) {
  const auto& [texture, format, orientation, portals] = dome;
  return std::tie(texture, format, orientation, portals);
}

// The members of a portal's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Portal& portal) {
  const auto& [width, height] = portal;
  return std::tie(width, height);
}

// The members of a light, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light& light) {
  const auto& [id, path, shape, intensity, exposure, normalization, color,
               color_temperature, cone_angle, ies_profile, instances,
               tilt_factors] = light;
  return std::tie(id, path, shape, intensity, exposure, normalization, color,
                  color_temperature, cone_angle, ies_profile, instances,
                  tilt_factors);
}

// The name of each shape of a light, in the order of Light::Shape.
inline constexpr std::array<std::string_view, 7> kLightShapeNames = {
    "sphere", "rect", "disk", "cylinder", "distant", "dome", "portal",
};
static_assert(kLightShapeNames.size() == std::variant_size_v<Light::Shape>);

// A camera, as the stage's Camera prim describes it, every length in meters
// (see include/umbra/device/camera_rays.h for the camera model).
struct Camera {
  // Its id among the cameras.
  CameraId id{};
  // The path of its prim ("/World/cam").
  std::string_view path;
  // How it projects the world onto its aperture.
  Projection projection = Projection::kPerspective;
  // The camera-to-world transform, one per motion sample. The camera looks
  // down its -Z axis, +Y up.
  std::span<const Imath::M44d> camera_to_world;
  // The distance from the lens to the film, in meters, for an object at
  // infinity: with the aperture, it sets the field of view of a perspective
  // camera. Unused by an orthographic one.
  double focal_length = 0.0;
  // The size of the film, horizontal then vertical, in meters: the window
  // a perspective camera sees through at the focal length, or the extent of
  // the world an orthographic camera sees.
  std::array<double, 2> aperture{};
  // How far the film's center lies from the lens's axis, horizontal then
  // vertical, in meters: a shift of the view without a turn of the camera.
  std::array<double, 2> aperture_offset{};
  // The near and far clipping distances, in meters along the camera's -Z
  // axis: it sees only what lies between the two planes across that axis.
  std::array<double, 2> clipping_range{};
  // The f-number of the lens, N = focal length over the diameter of the
  // lens's opening; 0 for a pinhole, with no depth of field.
  double f_stop = 0.0;
  // The distance from the lens to the plane in focus, in meters along the
  // camera's -Z axis; points on that plane image to a single point. Read
  // only with depth of field.
  double focus_distance = 0.0;
  // The linear scale of its physical exposure at the frame, from its
  // exposure attributes: responsivity · (time · ISO / 100 · 2ᴱ) / N², with E
  // exposure in stops and N exposure:fStop; 1 with their defaults. That
  // exposure f-stop is not f_stop, so a pinhole is still exposed.
  float exposure_scale = 1.0F;
};

// The members of a camera, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Camera& camera) {
  const auto& [id, path, projection, camera_to_world, focal_length, aperture,
               aperture_offset, clipping_range, f_stop, focus_distance,
               exposure_scale] = camera;
  return std::tie(id, path, projection, camera_to_world, focal_length, aperture,
                  aperture_offset, clipping_range, f_stop, focus_distance,
                  exposure_scale);
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_RENDER_DATA_H_
