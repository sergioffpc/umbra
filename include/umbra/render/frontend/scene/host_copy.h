// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The host copies. A host copy is what a prim of the render delegate
// converts its sync into, in umbra's types and laid out for the devices.
// The commit hands every device views of the host copies
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// A host copy is a staging buffer between Hydra and the devices. Hydra
// hands a prim its data in OpenUSD's types and units:
// - VtArrays of Gf vectors;
// - lengths in the stage's units;
// - polygons of any size;
// - colors in any color space.
//
// A prim's sync converts that data once, on the host, into the form every
// device renders from:
// - triangles wound counterclockwise;
// - lengths in meters (include/umbra/render/frontend/delegate/meters.h);
// - colors in ACEScg;
// - transforms typed by the spaces they join, for row vectors, one per
//   motion sample (include/umbra/base/math/transform.h).
//
// Nothing of OpenUSD is left in a host copy. So the devices, and the GPU
// module behind its ABI, never see an OpenUSD type.
//
// Layout. A host copy has the devices' own layout, which
// include/umbra/contract/prim/render_data.h owns. Each attribute of a prim is
// one array. A mesh's points, for example, are one array of Float3, not one
// array per component. Every numeric array is a HostBuffer, whose storage
// starts at a multiple of contract::prim::kBufferAlignment (16 bytes). Embree
// takes such arrays as shared buffers, and OptiX as vertex and index buffers.
// So a device copies them into its own memory with no conversion.
//
// Views. Devices get views of a host copy, not a copy of it. The change set
// (include/umbra/contract/prim/change_set.h) is spans and string_views that
// point into the host copies, with ids and flags. It owns nothing. During the
// commit, each device copies what a view gives into its own memory. A CPU
// device copies into its NUMA node's memory, and a GPU uploads. From then
// on, the device reads only its own copy. So a view is cheap to make. It
// crosses the GPU module's ABI as plain data. It cannot let a device keep
// or free the render delegate's memory.
//
// Lifetime. Views have a price: a lifetime rule.
// - A prim alone owns its host copy, from its sync until every device has
//   committed the frame.
// - Then the frame in progress frees the host copy
//   (src/render/frontend/session/frames_in_progress.h).
// - The views are valid only until then.
// - No device reads a host copy outside its own commit.
//
// Nothing keeps a host copy beside the devices' copies once every device
// has made its own. So a machine with one NUMA node and no GPU holds its
// geometry once while it renders.
//
// include/umbra/render/frontend/delegate/hydra.h says how Hydra's sync and the
// render delegate's commit split the work.
// include/umbra/render/frontend/commit/views.h says how a host copy becomes its
// views. The frame's statistics count the bytes a host copy holds, by kind
// (include/umbra/contract/metric/frame_statistics.h). AddBytes counts them as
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

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/render/frontend/ies/ies_tilt.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::scene {

// A numeric array of a host copy, which a view points into. It needs no
// allocator of its own. operator new aligns its storage to
// __STDCPP_DEFAULT_NEW_ALIGNMENT__, or to its elements' own alignment when
// that is larger. The static_assert below holds that this alignment is at
// least contract::prim::kBufferAlignment.
template <typename T>
using HostBuffer = std::vector<T>;
static_assert(__STDCPP_DEFAULT_NEW_ALIGNMENT__ >=
              contract::prim::kBufferAlignment);

// The device types that a host copy holds as they are. They are plain
// values with no pointer into other memory. So the host copy and its view
// share them.
using base::colorimetry::Color;
using base::colorimetry::ColorAlpha;
using contract::prim::DomeTextureFormat;
using contract::prim::Emission;
using contract::prim::Float3;
using contract::prim::Normalization;
using contract::prim::PrimvarRate;
using contract::prim::Projection;
using contract::prim::ShaderKind;
using contract::prim::Sidedness;
using contract::prim::SphereKind;
using contract::prim::Triangle;
using contract::product::Shutter;

// The numbers of a primvar: floats, or integers for a primvar of integers.
// The view splits them into two spans, one of them empty.
using Numbers = std::variant<HostBuffer<float>, HostBuffer<std::int32_t>>;

// The host copy behind contract::prim::Primvar. A primvar is a quantity that a
// mesh carries over its surface. It is given per point, per face, per corner,
// or once for the whole mesh. A device interpolates it to a hit as its rate
// says (include/umbra/render/frontend/delegate/mesh.h owns the rates).
struct Primvar {
  // Its name in the stage, such as "st" or "displayColor". Materials read
  // the primvar by its name. An instance's primvar of the same name
  // replaces it.
  std::string name;
  // How many values it has, and which element of the mesh each belongs to.
  PrimvarRate rate = PrimvarRate::kConstant;
  // The components of each value: 1, 2, 3, 4, or 16 for a 4 × 4 matrix,
  // row-major.
  contract::prim::ComponentCount components{1};
  // The values, `components` numbers each, one after another.
  Numbers values;
  // For kPerCorner only: three indices per triangle, in the triangle's
  // order. Each is the index of a value. So corners that share a value
  // store it once.
  HostBuffer<std::uint32_t> indices;

  // The number of values: the numbers held divided by `components`. It is 0
  // when `components` is 0.
  [[nodiscard]] std::size_t Count() const;
};

// A texture that a node or a light reads, named by what identifies its
// texels. Two readers of the same file in the same color space read one
// texture. The ledger holds it once
// (include/umbra/render/frontend/commit/ledger.h), which is why Texture has an
// ordering.
struct Texture {
  // The absolute path of its file. A UDIM set keeps its "<UDIM>" token.
  std::string file;
  // The color space of its texels, by its name in the OpenColorIO config. A
  // device converts the texels from it to ACEScg as it samples them
  // (include/umbra/base/bridge/ocio/ocio.h).
  std::string color_space;

  bool operator==(const Texture&) const = default;
  auto operator<=>(const Texture&) const = default;
};

// The value of a parameter of a material node, as the network authored it.
// - A vector or a point of N components is an std::array of N.
// - A 3 × 3 or 4 × 4 matrix is an std::array of 9 or 16, row-major.
// - A color is in ACEScg.
// - A texture is its file. The view replaces it with the texture's id.
using ParameterValue =
    std::variant<bool, std::int32_t, float, std::array<float, 2>,
                 std::array<float, 3>, std::array<float, 4>,
                 std::array<float, 9>, std::array<float, 16>, Color, ColorAlpha,
                 std::string, Texture, HostBuffer<std::int32_t>,
                 HostBuffer<float>, std::vector<std::string>>;

// The value a node gives one of its inputs, when the input is not
// connected. include/umbra/render/frontend/delegate/material.h explains
// material networks.
struct Parameter {
  // The input's name, as the node's MaterialX nodedef or .oso shader
  // declares it.
  std::string name;
  // The input's value.
  ParameterValue value;
};

// An input of a node connected to the output of another node. The input
// takes that output's value instead of a parameter.
struct Connection {
  // The input's name on the node that holds the connection.
  std::string input;
  // The node whose output the input reads, in MaterialNetwork::nodes.
  contract::prim::NodeIndex node;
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
  // The values of its inputs that are not connected.
  std::vector<Parameter> parameters;
  // Its inputs that take another node's output.
  std::vector<Connection> connections;
};

// The output of a node, by the node's index and the output's name.
struct NodeOutput {
  // The node, in MaterialNetwork::nodes.
  contract::prim::NodeIndex node;
  // The output's name on that node.
  std::string name;
};

// A material, as a network of nodes, with no shader code
// (docs/adr/0008-materials-cross-as-neutral-networks.md). No shader is
// compiled from the network.
struct MaterialNetwork {
  // The path of its prim, or the name of a material of umbra's.
  std::string path;
  // Its nodes. Connections and the surface refer to them by index.
  std::vector<MaterialNode> nodes;
  // The output whose closure shades the surface.
  NodeOutput surface;
};

// A placement in the world of what is defined in `Space`. A mesh is defined
// in its object space, and a light in its own.
template <typename Space>
struct Placement {
  // Its transform, in meters, one per motion sample, for row vectors
  // (include/umbra/base/math/transform.h). There is more than one only when the
  // placement moves within the shutter
  // (include/umbra/render/frontend/delegate/motion.h).
  HostBuffer<base::math::Transformd<Space, base::math::World>> to_world;
  // Its own primvars, constant, one value each. They take the place of the
  // mesh's primvars of the same name. A light's placement has none.
  std::vector<Primvar> primvars;
};

// A placement of a mesh.
using Instance = Placement<base::math::Object>;
// A placement of a light.
using LightInstance = Placement<base::math::Light>;

// A triangle mesh, in meters, in its object space, wound counterclockwise.
// It comes from a mesh of any polygons, or from the triangles diced from a
// limit surface, as include/umbra/render/frontend/delegate/mesh.h says. A
// device holds it once, as a prototype, for all its instances.
struct Mesh {
  // The path of its prim, such as "/World/Car/Body".
  std::string path;
  // The positions of its points, in meters in object space. There is one
  // array per motion sample, and every array has the same length.
  std::vector<HostBuffer<Float3>> points;
  // Three indices into each array of `points` per triangle, wound
  // counterclockwise (include/umbra/render/frontend/delegate/mesh.h owns the
  // winding).
  HostBuffer<Triangle> triangles;
  // The source face of each triangle, as an index into face_vertex_counts.
  HostBuffer<std::uint32_t> source_faces;
  // The number of vertices of each of its original polygons, holes included.
  HostBuffer<std::uint32_t> face_vertex_counts;
  // Unit normals, three components, at any rate but kConstant.
  Primvar normals;
  // Its other primvars, at the rates
  // include/umbra/render/frontend/delegate/mesh.h converts them to.
  std::vector<Primvar> primvars;
  // Whether the back of its triangles is seen.
  Sidedness sidedness = Sidedness::kSingleSided;
  // Its materials, by the ids the commit assigns. Its own comes first, then
  // those of its GeomSubsets that bind one.
  HostBuffer<contract::prim::MaterialId> materials;
  // The material of each triangle, as an index into `materials`. It is
  // empty when every triangle has materials[0].
  HostBuffer<std::uint32_t> triangle_materials;
  // The light its surface emits (UsdLux's MeshLightAPI), with its color in
  // ACEScg. It is none for a mesh that is not a mesh light.
  std::optional<Emission> emission;
};

// The change flags of a mesh's host copy given whole: every member of it,
// and its instances. An added prototype carries them all, since a device
// holds nothing of it before.
inline constexpr contract::prim::ChangeFlags kWholeMesh =
    contract::prim::ChangeFlags::kPlacement |
    contract::prim::ChangeFlags::kTopology |
    contract::prim::ChangeFlags::kPrimvars |
    contract::prim::ChangeFlags::kMaterials |
    contract::prim::ChangeFlags::kEmission;

// The change flags that name each group of members of a mesh's host copy
// and of its instances, as contract::prim::UpdatedPrototype lists them. A
// change gives a group when it has any of the group's flags. An update's view
// points only at the groups it gives. So a device copies only what
// changed.
struct MeshMemberFlags {
  // Its points. New topology brings new points with it.
  contract::prim::ChangeFlags points = contract::prim::ChangeFlags::kPoints |
                                       contract::prim::ChangeFlags::kTopology;
  // Its triangles, source faces, face-vertex counts and sidedness.
  contract::prim::ChangeFlags topology = contract::prim::ChangeFlags::kTopology;
  // Its normals and its other primvars.
  contract::prim::ChangeFlags primvars = contract::prim::ChangeFlags::kPrimvars;
  // Its materials and the material of each triangle.
  contract::prim::ChangeFlags materials =
      contract::prim::ChangeFlags::kMaterials;
  // Its instances.
  contract::prim::ChangeFlags instances =
      contract::prim::ChangeFlags::kPlacement;
  // Its emission.
  contract::prim::ChangeFlags emission = contract::prim::ChangeFlags::kEmission;
};
// The one grouping of a mesh's members, which views.cc reads.
inline constexpr MeshMemberFlags kMeshMembers{};

// An IES profile, in type C photometry. It is the host copy behind
// contract::prim::IesProfile, whose members say the units and ranges.
// src/render/frontend/delegate/ies_profile.h explains IES profiles.
struct IesProfile {
  // The vertical angles, ascending, within 0 and π. The angle 0 is the
  // profile's nadir.
  HostBuffer<base::quantity::Radians<float>> vertical_angles;
  // The horizontal angles, ascending, within 0 and 2π.
  HostBuffer<base::quantity::Radians<float>> horizontal_angles;
  // The luminous intensity at each angle. For each horizontal angle, it
  // holds one value per vertical angle. The horizontal angles follow one
  // after another.
  HostBuffer<base::quantity::Candelas<float>> candelas;
  // Its mean intensity over the sphere. A profile whose vertical angles end
  // by about 95.7° takes the mean over the hemisphere
  // (src/render/frontend/delegate/ies_profile.h).
  base::quantity::Candelas<float> power{0.0F};
  // With kNormalized, what the profile gives is divided by `power`. So it
  // shapes the light without changing its power (shaping:ies:normalize).
  Normalization normalization = Normalization::kUnnormalized;
  // Its TILT data, which gives each instance of its light a tilt factor. It
  // is none for TILT=NONE.
  std::optional<ies::IesTilt> tilt;
};

// A light: an emitter of one of six shapes, or a portal. It is the host
// copy behind contract::prim::Light, whose shapes and members say their axes
// and units in full (include/umbra/contract/prim/light.h).
// include/umbra/render/frontend/delegate/light.h says how UsdLux's intensity,
// exposure and normalize make its emission.
// include/umbra/render/backend/light/light_shapes.h says how a ray meets each
// shape.
struct Light {
  // A sphere around its origin.
  struct Sphere {
    // Its radius.
    base::quantity::Meters<double> radius{0.0};
    // Whether it emits from its surface or from its center.
    SphereKind kind = SphereKind::kSurface;
  };
  // A rectangle in its XY plane, centered on its origin, emitting toward
  // -Z.
  struct Rect {
    // Its side along X.
    base::quantity::Meters<double> width{0.0};
    // Its side along Y.
    base::quantity::Meters<double> height{0.0};
    // The texture that colors it, if any.
    std::optional<Texture> texture;
  };
  // A disk in its XY plane, centered on its origin, emitting toward -Z.
  struct Disk {
    // Its radius.
    base::quantity::Meters<double> radius{0.0};
  };
  // A cylinder along its X axis, centered on its origin, without caps.
  struct Cylinder {
    // Its length along X.
    base::quantity::Meters<double> length{0.0};
    // Its radius.
    base::quantity::Meters<double> radius{0.0};
  };
  // A light infinitely far away, shining toward -Z.
  struct Distant {
    // The angle it subtends. It is 0 for parallel light.
    base::quantity::Radians<double> angular_diameter{0.0};
  };
  // The environment, infinitely far away.
  struct Dome {
    // The texture that colors it, if any.
    std::optional<Texture> texture;
    // How the texture maps onto the sphere of directions.
    DomeTextureFormat format = DomeTextureFormat::kAutomatic;
    // The rotation from the dome's own frame, which its texture maps in, to
    // the light's space.
    base::math::Transformd<base::math::Dome, base::math::Light> orientation;
    // Its portals, by the ids the commit assigns.
    HostBuffer<contract::prim::LightId> portals;
  };
  // An opening that guides the sampling of the dome lights that target it.
  // It emits nothing. It holds no pointer, so the host copy shares the
  // device's type.
  using Portal = contract::prim::Light::Portal;
  // What it is, with its size.
  using Shape =
      std::variant<Sphere, Rect, Disk, Cylinder, Distant, Dome, Portal>;

  // The path of its prim, such as "/World/key".
  std::string path;
  // Its shape.
  Shape shape;
  // Its luminance before its color is intensity · 2ᴱ, with E the exposure.
  // This is the intensity.
  base::quantity::Nits<float> intensity{1.0F};
  // The exposure E.
  base::quantity::Stops<float> exposure{0.0F};
  // Whether its emission is divided by its size. The size is its area, or
  // its solid angle for a distant light. So its power does not change with
  // its size.
  Normalization normalization = Normalization::kUnnormalized;
  // The color it emits, in ACEScg.
  Color color{.rgb = {1.0F, 1.0F, 1.0F}};
  // The temperature of the blackbody that multiplies its color. It is none
  // for its color alone.
  std::optional<base::quantity::Kelvins<float>> color_temperature;
  // The half-angle of the cone around -Z outside which it emits nothing,
  // from 0 to π. It is π for no cone.
  base::quantity::Radians<float> cone_angle{std::numbers::pi_v<float>};
  // The candela distribution that shapes its emission, if any.
  std::optional<IesProfile> ies_profile;
  // Its placements, without primvars.
  std::vector<LightInstance> instances;
  // The tilt factor of each instance, which scales its emission. It is 1
  // when its IES profile has no TILT data.
  HostBuffer<float> tilt_factors;
};

// A camera: the host copy behind contract::prim::Camera. The members describe a
// pinhole or thin lens camera model
// (include/umbra/render/backend/camera/camera_rays.h).
struct Camera {
  // The path of its prim, such as "/World/cam".
  std::string path;
  // Perspective or orthographic.
  Projection projection = Projection::kPerspective;
  // Its transform, one per motion sample.
  HostBuffer<base::math::Transformd<base::math::Camera, base::math::World>>
      camera_to_world;
  // The distance from the lens to the film.
  base::quantity::Meters<double> focal_length{0.0};
  // The film's size, horizontal then vertical.
  std::array<base::quantity::Meters<double>, 2> aperture{};
  // The film's offset from the lens axis, horizontal then vertical.
  std::array<base::quantity::Meters<double>, 2> aperture_offset{};
  // The near and far clipping distances, along -Z.
  std::array<base::quantity::Meters<double>, 2> clipping_range{};
  // The lens's f-number. It is 0 for a pinhole, with no depth of field.
  double f_stop = 0.0;
  // The distance in focus, along -Z.
  base::quantity::Meters<double> focus_distance{0.0};
  // The linear scale of its physical exposure at the frame. It is 1 with
  // the default exposure attributes.
  // NOLINTNEXTLINE(umbra-unit-field): a linear scale has no unit.
  float exposure_scale = 1.0F;
};

// Adds the bytes `mesh` holds to `bytes`, by kind: its points, its indices,
// and the values of its primvars and normals.
void AddBytes(const Mesh& mesh, contract::metric::HostCopyStatistics& bytes);
// Adds the bytes `instances` hold to `bytes`: their transforms, and the
// values of their primvars.
void AddBytes(std::span<const Instance> instances,
              contract::metric::HostCopyStatistics& bytes);
// Adds the bytes `instances` hold to `bytes`, as for the instances of a
// mesh.
void AddBytes(std::span<const LightInstance> instances,
              contract::metric::HostCopyStatistics& bytes);
// Adds the bytes `light` holds to `bytes`: the light itself, its arrays and
// its texture, and its instances, as for those of a mesh.
void AddBytes(const Light& light, contract::metric::HostCopyStatistics& bytes);
// Adds the bytes `camera` holds to `bytes`: the camera itself and its
// transforms.
void AddBytes(const Camera& camera,
              contract::metric::HostCopyStatistics& bytes);
// Adds the bytes `network` holds to `bytes`: its nodes, parameters,
// connections and strings.
void AddBytes(const MaterialNetwork& network,
              contract::metric::HostCopyStatistics& bytes);

}  // namespace umbra::render::frontend::scene

UMBRA_ASSUME_NONNULL_END
