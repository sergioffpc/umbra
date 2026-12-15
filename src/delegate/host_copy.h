// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The host copies: what the prims of the render delegate convert their sync
// into, in umbra's types, laid out for the devices, and what the commit
// hands every device views of
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// A host copy is a staging buffer between Hydra and the devices. Hydra hands a
// prim its data in OpenUSD's types and units: VtArrays of Gf vectors, lengths
// in the stage's units, polygons of any size, colors in any color space. A
// prim's sync converts that once, on the host, into the form every device
// renders from: triangles wound counterclockwise, lengths in meters
// (src/delegate/meters.h), colors in ACEScg, transforms typed by the spaces
// they join (include/umbra/math/transform.h), for row vectors, one per motion
// sample. Nothing of OpenUSD is left in it, so that the devices, and the GPU
// module behind its ABI, never see an OpenUSD type.
//
// Its layout is the devices' own (include/umbra/device/render_data.h owns
// it): each attribute of a prim is one array (its points one array of
// Float3, not one per component), every numeric array a HostBuffer whose
// storage starts at a multiple of device::kBufferAlignment (16 bytes). Embree
// takes such arrays as shared buffers and OptiX as vertex and index
// buffers, so a device copies them into its own memory with no conversion.
//
// Devices get views of a host copy, not a copy of it: the change set
// (include/umbra/device/change_set.h) is spans and string_views that point into
// the host copies, with ids and flags, and owns nothing. Each device copies
// what a view gives into its own memory during the commit, a CPU device into
// its NUMA node's and a GPU by upload, and from then on reads only that. A view
// is therefore cheap to make, crosses the GPU module's ABI as plain data, and
// cannot let a device keep or free the delegate's memory. The price is a
// lifetime rule: a prim owns its host copy alone from its sync until every
// device has committed the frame, when the frame in progress frees it
// (src/delegate/frames_in_progress.h); the views are valid only until then, and
// no device reads a host copy outside its own commit. Nothing keeps a host copy
// beside the devices' copies once every device has made its own, so a machine
// with one NUMA node and no GPU holds its geometry once while it renders. How
// Hydra's sync and the delegate's commit split that work is in
// src/delegate/hydra.h; how a host copy becomes its views is in
// src/delegate/views.h. The bytes a host copy holds, by kind, go in the frame's
// statistics (include/umbra/render/frame_statistics.h), counted by AddBytes as
// the commit starts.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "ies_tilt.h"
#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/render_data.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/render/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal::host {

// A numeric array of a host copy, which a view points into. It needs no
// allocator of its own: operator new aligns its storage to
// __STDCPP_DEFAULT_NEW_ALIGNMENT__, and to its elements' own alignment when
// that is larger, and the static_assert below holds that this is at least
// device::kBufferAlignment.
template <typename T>
using HostBuffer = std::vector<T>;
static_assert(__STDCPP_DEFAULT_NEW_ALIGNMENT__ >= device::kBufferAlignment);

// The device types a host copy holds as they are: plain values with no
// pointer into other memory, so the host copy and its view share them.
using device::Color;
using device::ColorAlpha;
using device::DomeTextureFormat;
using device::Emission;
using device::Float3;
using device::Normalization;
using device::PrimvarRate;
using device::Projection;
using device::ShaderKind;
using device::Shutter;
using device::Sidedness;
using device::Triangle;

// The numbers of a primvar: floats, or integers for a primvar of integers.
// The view splits it into two spans, one of them empty.
using Numbers = std::variant<HostBuffer<float>, HostBuffer<std::int32_t>>;

// The host copy behind device::Primvar: a quantity a mesh carries over its
// surface, given per point, per face, per corner or once for the whole
// mesh, which a device interpolates to a hit as its rate says
// (src/delegate/mesh.h owns the rates).
struct Primvar {
  // Its name in the stage ("st", "displayColor"), by which materials read
  // it and an instance's primvar of the same name replaces it.
  std::string name;
  // How many values it has and which element of the mesh each belongs to.
  PrimvarRate rate = PrimvarRate::kConstant;
  // The components of each value: 1, 2, 3, 4, or 16 for a 4 × 4 matrix,
  // row-major.
  std::uint32_t components = 1;
  // The values, `components` numbers each, one after another.
  Numbers values;
  // kPerCorner only: three per triangle, in the triangle's order, each the
  // index of a value, so that corners that share a value store it once.
  HostBuffer<std::uint32_t> indices;

  // The number of values: the numbers held divided by `components`, and 0
  // when `components` is 0.
  [[nodiscard]] std::size_t Count() const;
};

// A texture a node or a light reads, named by what identifies its texels.
// Two readers of the same file in the same color space are one texture,
// which the ledger holds once (src/delegate/ledger.h); hence its ordering.
struct Texture {
  // The absolute path of its file; a UDIM set keeps its "<UDIM>" token.
  std::string file;
  // The color space of its texels, by its name in the OpenColorIO config,
  // from which a device converts them to ACEScg as it samples them
  // (include/umbra/ext/ocio/ocio.h).
  std::string color_space;

  bool operator==(const Texture&) const = default;
  auto operator<=>(const Texture&) const = default;
};

// The value of a parameter of a material node, as the network authored it:
// a vector or a point of N components is an std::array of N, a 3 × 3 or 4 × 4
// matrix one of 9 or 16, row-major. A color is in ACEScg; a texture is its
// file, which the view replaces with the texture's id.
using ParameterValue =
    std::variant<bool, std::int32_t, float, std::array<float, 2>,
                 std::array<float, 3>, std::array<float, 4>,
                 std::array<float, 9>, std::array<float, 16>, Color, ColorAlpha,
                 std::string, Texture, HostBuffer<std::int32_t>,
                 HostBuffer<float>, std::vector<std::string>>;

// The value a node gives one of its inputs, when the input is not
// connected. A material network is summarized here; see
// src/delegate/material.h.
struct Parameter {
  // The input's name, as the node's MaterialX nodedef or .oso shader
  // declares it.
  std::string name;
  ParameterValue value;
};

// An input of a node connected to the output of another node: the input
// takes that output's value instead of a parameter.
struct Connection {
  // The input's name on the node that holds the connection.
  std::string input;
  // An index into MaterialNetwork::nodes: the node whose output it reads.
  std::size_t node = 0;
  // The output's name on that node.
  std::string output;
};

// A node of a material network: one shader, its parameters, and the inputs
// it takes from other nodes.
struct MaterialNode {
  // Its name in the network, unique within it.
  std::string name;
  // Whether `shader` is a MaterialX nodedef or an OSL shader.
  ShaderKind kind = ShaderKind::kMaterialX;
  // The MaterialX nodedef id, or the absolute path of the .oso shader.
  std::string shader;
  std::vector<Parameter> parameters;
  std::vector<Connection> connections;
};

// The output of a node, by the node's index and the output's name.
struct NodeOutput {
  // An index into MaterialNetwork::nodes.
  std::size_t node = 0;
  // The output's name on that node.
  std::string name;
};

// A material, as a network of nodes, with no shader code: the host is to
// compile it for each kind of device at the commit
// (docs/adr/0008-materials-cross-as-neutral-networks.md); nothing compiles
// it yet.
struct MaterialNetwork {
  // The path of its prim, or the name of a material of umbra's.
  std::string path;
  // Its nodes; connections and the surface refer to them by index.
  std::vector<MaterialNode> nodes;
  // The output whose closure shades the surface.
  NodeOutput surface;
};

// A placement in the world of what is defined in `Space`: of a mesh, in
// its object space, or of a light, in its own.
template <typename Space>
struct Placement {
  // Its transform, in meters, one per motion sample, for row vectors
  // (include/umbra/math/transform.h): more than one only when it moves
  // within the shutter (src/delegate/motion.h).
  HostBuffer<math::Transformd<Space, math::World>> to_world;
  // Its own primvars, constant, one value each: they take the place of the
  // mesh's of the same name. A light's has none.
  std::vector<Primvar> primvars;
};

// A placement of a mesh.
using Instance = Placement<math::Object>;
// A placement of a light.
using LightInstance = Placement<math::Light>;

// A triangle mesh, in meters, in its object space, wound counterclockwise:
// a mesh of any polygons, or the triangles diced from a limit surface,
// converted as src/delegate/mesh.h says. A device holds it once, as a
// prototype, for all its instances.
struct Mesh {
  // The path of its prim ("/World/Car/Body").
  std::string path;
  // The positions of its points, in meters in object space, one array per
  // motion sample, every array as long.
  std::vector<HostBuffer<Float3>> points;
  // Three indices into each array of `points` per triangle, wound
  // counterclockwise (src/delegate/mesh.h owns the winding).
  HostBuffer<Triangle> triangles;
  // The source face of each triangle: an index into face_vertex_counts.
  HostBuffer<std::uint32_t> source_faces;
  // The number of vertices of each of its original polygons, holes included.
  HostBuffer<std::uint32_t> face_vertex_counts;
  // Unit normals, three components, at any rate but kConstant.
  Primvar normals;
  // Its other primvars, at the rates src/delegate/mesh.h converts them to.
  std::vector<Primvar> primvars;
  // Whether the back of its triangles is seen.
  Sidedness sidedness = Sidedness::kSingleSided;
  // Its materials, by the ids the commit assigns: its own first, then those
  // of its GeomSubsets bound to one.
  HostBuffer<device::MaterialId> materials;
  // The material of each triangle, an index into `materials`; empty when
  // every triangle has materials[0].
  HostBuffer<std::uint32_t> triangle_materials;
  // The light its surface emits (UsdLux's MeshLightAPI), its color in
  // ACEScg; none for a mesh that is not a mesh light.
  std::optional<Emission> emission;
};

// The change flags of a mesh's host copy given whole: every member of it,
// and its instances. An added prototype carries them all, since a device
// holds nothing of it yet.
inline constexpr device::ChangeFlags kWholeMesh =
    device::ChangeFlags::kPlacement | device::ChangeFlags::kTopology |
    device::ChangeFlags::kPrimvars | device::ChangeFlags::kMaterials |
    device::ChangeFlags::kEmission;

// The change flags that name each group of members of a mesh's host copy
// and of its instances, as device::UpdatedPrototype lists them: a change
// gives a group when it has any of the group's flags. An update's view
// points only at the groups it gives, so a device copies only what changed.
struct MeshMemberFlags {
  // Its points: new topology brings new points with it.
  device::ChangeFlags points =
      device::ChangeFlags::kPoints | device::ChangeFlags::kTopology;
  // Its triangles, source faces, face-vertex counts and sidedness.
  device::ChangeFlags topology = device::ChangeFlags::kTopology;
  // Its normals and its other primvars.
  device::ChangeFlags primvars = device::ChangeFlags::kPrimvars;
  // Its materials and the material of each triangle.
  device::ChangeFlags materials = device::ChangeFlags::kMaterials;
  // Its instances.
  device::ChangeFlags instances = device::ChangeFlags::kPlacement;
  // Its emission.
  device::ChangeFlags emission = device::ChangeFlags::kEmission;
};
// The one grouping of a mesh's members, which views.cc reads.
inline constexpr MeshMemberFlags kMeshMembers{};

// An IES profile, in type C photometry: the host copy behind
// device::IesProfile, whose members say the units and ranges. See
// src/delegate/ies_profile.h.
struct IesProfile {
  // Ascending, within 0 and π: 0 is the profile's nadir.
  HostBuffer<core::Radians<float>> vertical_angles;
  // Ascending, within 0 and 2π.
  HostBuffer<core::Radians<float>> horizontal_angles;
  // The luminous intensity, in candelas, at each angle: as many as vertical
  // angles for each horizontal angle, one horizontal angle after another.
  HostBuffer<float> candelas;
  // Its mean intensity, in candelas, over the sphere, or the hemisphere for
  // a profile whose vertical angles end by about 95.7°
  // (src/delegate/ies_profile.h).
  float power = 0.0F;
  // kNormalized: what it gives is divided by `power`, so that it shapes the
  // light without changing its power (shaping:ies:normalize).
  Normalization normalization = Normalization::kUnnormalized;
  // Its TILT data, which gives each instance of its light a tilt factor;
  // none for TILT=NONE.
  std::optional<IesTilt> tilt;
};

// A light, an emitter of one of six shapes or a portal: the host copy behind
// device::Light, whose shapes and members say their axes and units in full
// (include/umbra/device/light.h). How UsdLux's intensity, exposure and
// normalize make its emission is in src/delegate/light.h; how a ray meets each
// shape is in include/umbra/light/light_shapes.h.
struct Light {
  // A sphere around its origin.
  struct Sphere {
    core::Meters<double> radius{0.0};
  };
  // A rectangle in its XY plane, centered on its origin, emitting toward
  // -Z; its sides along X then Y.
  struct Rect {
    core::Meters<double> width{0.0};
    core::Meters<double> height{0.0};
    // The texture that colors it, if any.
    std::optional<Texture> texture;
  };
  // A disk in its XY plane, centered on its origin, emitting toward -Z.
  struct Disk {
    core::Meters<double> radius{0.0};
  };
  // A cylinder along its X axis, centered on its origin, without caps.
  struct Cylinder {
    core::Meters<double> length{0.0};
    core::Meters<double> radius{0.0};
  };
  // A light infinitely far away, shining toward -Z, by the diameter it
  // subtends: 0 for parallel light.
  struct Distant {
    core::Radians<double> angular_diameter{0.0};
  };
  // The environment, infinitely far away.
  struct Dome {
    // The texture that colors it, if any.
    std::optional<Texture> texture;
    // How the texture maps onto the sphere of directions.
    DomeTextureFormat format = DomeTextureFormat::kAutomatic;
    // The rotation from the dome's own frame, the frame its texture maps
    // in, to the light's space.
    math::Transformd<math::Dome, math::Light> orientation;
    // Its portals, by the ids the commit assigns.
    HostBuffer<device::LightId> portals;
  };
  // An opening that guides the sampling of the domes that target it, and
  // emits nothing; it holds no pointer, so the host copy shares the
  // device's type.
  using Portal = device::Light::Portal;
  // What it is, with its size.
  using Shape =
      std::variant<Sphere, Rect, Disk, Cylinder, Distant, Dome, Portal>;

  // The path of its prim ("/World/key").
  std::string path;
  Shape shape;
  // Its luminance, in nits, before its color: intensity · 2ᴱ, E the exposure in
  // stops.
  float intensity = 1.0F;
  float exposure = 0.0F;
  // Whether its emission is divided by its size, its area or, for a distant
  // light, its solid angle, so that its power does not change with it.
  Normalization normalization = Normalization::kUnnormalized;
  // The color it emits, in ACEScg.
  Color color{.rgb = {1.0F, 1.0F, 1.0F}};
  // The temperature, in kelvin, of the blackbody that multiplies its color;
  // none for its color alone.
  std::optional<float> color_temperature;
  // The half-angle of the cone around -Z outside which it emits nothing,
  // from 0 to π; π for no cone.
  core::Radians<float> cone_angle{std::numbers::pi_v<float>};
  // The candela distribution that shapes its emission, if any.
  std::optional<IesProfile> ies_profile;
  // Its placements, without primvars.
  std::vector<LightInstance> instances;
  // The tilt factor of each instance, which scales its emission: 1 when its
  // IES profile has no TILT data.
  HostBuffer<float> tilt_factors;
};

// A camera: the host copy behind device::Camera. The camera
// model these members describe, pinhole or thin lens, is in
// include/umbra/camera/camera_rays.h.
struct Camera {
  // The path of its prim ("/World/cam").
  std::string path;
  // Perspective or orthographic.
  Projection projection = Projection::kPerspective;
  // Its transform, one per motion sample.
  HostBuffer<math::Transformd<math::Camera, math::World>> camera_to_world;
  // The distance from the lens to the film.
  core::Meters<double> focal_length{0.0};
  // The film's size, horizontal then vertical.
  std::array<core::Meters<double>, 2> aperture{};
  // The film's offset from the lens axis, horizontal then vertical.
  std::array<core::Meters<double>, 2> aperture_offset{};
  // The near and far clipping distances, along -Z.
  std::array<core::Meters<double>, 2> clipping_range{};
  // The lens's f-number; 0 for a pinhole, with no depth of field.
  double f_stop = 0.0;
  // The distance in focus, along -Z.
  core::Meters<double> focus_distance{0.0};
  // The linear scale of its physical exposure at the frame; 1 with the
  // default exposure attributes.
  float exposure_scale = 1.0F;
};

// Adds the bytes `mesh` holds to `bytes`, by kind: its points, its
// indices, and the values of its primvars and normals.
void AddBytes(const Mesh& mesh, render::HostCopyStatistics& bytes);
// Adds the bytes `instances` hold to `bytes`: their transforms, and the
// values of their primvars.
void AddBytes(std::span<const Instance> instances,
              render::HostCopyStatistics& bytes);
// See the instances of a mesh.
void AddBytes(std::span<const LightInstance> instances,
              render::HostCopyStatistics& bytes);
// Adds the bytes `light` holds to `bytes`: itself, its arrays and texture,
// and its instances, as those of a mesh.
void AddBytes(const Light& light, render::HostCopyStatistics& bytes);
// Adds the bytes `camera` holds to `bytes`: itself and its transforms.
void AddBytes(const Camera& camera, render::HostCopyStatistics& bytes);
// Adds the bytes `network` holds to `bytes`: its nodes, parameters,
// connections and strings.
void AddBytes(const MaterialNetwork& network,
              render::HostCopyStatistics& bytes);

}  // namespace umbra::delegate::internal::host

UMBRA_ASSUME_NONNULL_END
