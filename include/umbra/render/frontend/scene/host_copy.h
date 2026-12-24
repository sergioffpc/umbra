// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The host copies: the scene in umbra's own form, on its way from Hydra to
// the devices. This file owns what a host copy is, what a view of it is, and
// what the scene is.
//
// The problem. A scene reaches umbra as a USD stage, a tree of objects that
// USD calls prims (include/umbra/base/bridge/usd/stage.h). Hydra, OpenUSD's
// rendering framework, has umbra read the prims that changed. Their data comes
// in OpenUSD's types, and in many forms. One stage measures in centimeters, and
// another in meters. A mesh has polygons of any size, and a color may be in any
// color space. The devices, the CPUs and GPUs that render, need one fixed form,
// in their own memory (include/umbra/device/pipeline/device.h). If each device
// converted the data, the same work would run once per device, and every device
// would need OpenUSD.
//
// The solution. umbra converts each prim once, outside the devices, on what is
// called the host. The result is the prim's host copy, which holds no OpenUSD
// type. All the host copies together are the scene. A frame moves the data in
// two steps:
//
//    USD stage         host copy             memory of each device
//   ┌──────────┐ sync ┌──────────┐  commit  ┌─────────────────────┐
//   │ OpenUSD's│─────▶│ umbra's  │────┬────▶│ cpu0's own copy     │
//   │ types    │      │ types    │    │     ├─────────────────────┤
//   └──────────┘      └──────────┘    └────▶│ gpu0's own copy     │
//                      freed after          └─────────────────────┘
//
// In the sync, each prim reads its data and fills its host copy. In the commit,
// every device copies the data into its own memory
// (include/umbra/render/frontend/delegate/hydra.h).
//
// What the sync converts:
// - Polygons become triangles, wound counterclockwise
//   (include/umbra/render/frontend/delegate/mesh.h).
// - Lengths become meters. In a stage in centimeters, 250 becomes 2.5 m
//   (include/umbra/render/frontend/delegate/meters.h).
// - The colors of lights, of materials and of displayColor become ACEScg
//   (include/umbra/base/colorimetry/colorimetry.h). A texture stays in its
//   file. The host copy holds only the file's path and its color space.
// - Transforms become umbra's, for row vectors, one per motion sample
//   (include/umbra/base/math/transform.h).
//
// Layout. A host copy already has the layout that the devices use
// (include/umbra/contract/prim/render_data.h). Each attribute is one array: the
// points of a mesh are one array of Float3, not one array per coordinate. Every
// numeric array is a HostBuffer, whose memory starts at a multiple of 16 bytes.
// The libraries that trace rays read such arrays as they are: Embree as shared
// buffers, OptiX as vertex and index buffers. So a device copies the bytes, and
// converts nothing.
//
// Views. The commit gives the devices views of the host copies. A view is the
// address and the length of an array, as a std::span or a std::string_view,
// beside plain values such as ids and flags. A view of a million points is as
// small as a view of three. It owns nothing, so a device cannot free the host's
// memory, or keep it alive. It is plain data, so it can cross into the GPU
// module, which is built apart. include/umbra/render/frontend/commit/views.h
// makes the views, and include/umbra/contract/prim/change_set.h lists them.
//
// Lifetime. A view is valid only while the array it points to exists. So
// everything happens in one order
// (docs/adr/0013-devices-render-from-their-own-memory.md):
// 1. The sync fills the host copy, which its prim alone owns. After the first
//    frame, only the prims that changed are filled, and a mesh keeps only the
//    members that changed.
// 2. Each device copies what the views show during its own commit. No device
//    reads a host copy at any other time.
// 3. Once every device has committed, the frame in progress frees the host
//    copies, and the views end with them. If a device never commits, the frame
//    frees them before the next sync
//    (src/render/frontend/session/frames_in_progress.h).
//
// From then on only the devices' copies exist. A machine with one NUMA node and
// no GPU has one device, so it holds its geometry once while it renders. The
// materials that umbra makes itself have no prim: the commit makes their
// networks, and keeps them for as long as its change set.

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

// A numeric array of a host copy. operator new aligns its storage to
// __STDCPP_DEFAULT_NEW_ALIGNMENT__ or more. The static_assert holds that this
// is enough for the devices, so the array takes no allocator of its own.
template <typename T>
using HostBuffer = std::vector<T>;
static_assert(__STDCPP_DEFAULT_NEW_ALIGNMENT__ >=
              contract::prim::kBufferAlignment);

// The device types that a host copy holds as they are. They are plain values
// with no pointer, so the host copy and its view share them.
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

// The host copy behind contract::prim::Primvar. A primvar is a named value on a
// surface, such as a color. Its rate says whether it is given per point, face
// or corner, or once (include/umbra/render/frontend/delegate/mesh.h).
struct Primvar {
  // Its name in the stage, such as "st" or "displayColor". Materials read
  // the primvar by its name. An instance's primvar of the same name
  // replaces it.
  std::string name;
  // Which element of the mesh each value belongs to.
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
// texels, its pixels. Two readers of the same file in the same color space read
// one texture. The ledger holds it once, in a map ordered by Texture
// (include/umbra/render/frontend/commit/ledger.h).
struct Texture {
  // The absolute path of its file. A texture split over several files, a UDIM
  // set, keeps the token "<UDIM>" where each file has its number.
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

// The value a node gives one of its inputs that is not connected
// (include/umbra/render/frontend/delegate/material.h).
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

// A node of a material network: one shader, its parameters, and the inputs it
// takes from other nodes. The shader is a standard one of MaterialX, which a
// nodedef id names, or a compiled OSL shader, an .oso file.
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

// A material, as a network of nodes, with no shader code. No shader is compiled
// from it (docs/adr/0008-materials-cross-as-neutral-networks.md).
struct MaterialNetwork {
  // The path of its prim, or the name of a material of umbra's.
  std::string path;
  // Its nodes. Connections and the surface refer to them by index.
  std::vector<MaterialNode> nodes;
  // The output that says how the surface scatters light, as a closure
  // (include/umbra/render/frontend/delegate/material.h).
  NodeOutput surface;
};

// A placement in the world of what is defined in `Space`: a mesh in its object
// space, or a light in its own
// (include/umbra/render/frontend/delegate/instancer.h).
template <typename Space>
struct Placement {
  // Its transform, in meters, one per motion sample. There is more than one
  // only when the placement moves within the shutter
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
// Its triangles are cut from polygons, or from a limit surface
// (include/umbra/render/frontend/subdivision/subdivision.h). A device holds it
// once, as a prototype, for all its instances.
struct Mesh {
  // The path of its prim, such as "/World/Car/Body".
  std::string path;
  // The positions of its points, in meters in object space. There is one
  // array per motion sample, and every array has the same length.
  std::vector<HostBuffer<Float3>> points;
  // Three indices into each array of `points` per triangle, counterclockwise
  // seen from the front (include/umbra/render/frontend/delegate/mesh.h).
  HostBuffer<Triangle> triangles;
  // The source face of each triangle, the polygon it is cut from, as an index
  // into face_vertex_counts.
  HostBuffer<std::uint32_t> source_faces;
  // The number of vertices of each of its original polygons, holes included.
  HostBuffer<std::uint32_t> face_vertex_counts;
  // Unit normals, three components, at any rate but kConstant.
  Primvar normals;
  // Its other primvars, at the rates
  // include/umbra/render/frontend/delegate/mesh.h converts them to.
  std::vector<Primvar> primvars;
  // Whether the scene asks for the back of its triangles to be seen too.
  Sidedness sidedness = Sidedness::kSingleSided;
  // Its materials, by the ids the commit assigns. Its own comes first, then
  // those of its GeomSubsets, sets of its faces, that bind one.
  HostBuffer<contract::prim::MaterialId> materials;
  // The material of each triangle, as an index into `materials`. It is
  // empty when every triangle has materials[0].
  HostBuffer<std::uint32_t> triangle_materials;
  // The light its surface emits (UsdLux's MeshLightAPI), with its color in
  // ACEScg. It is none for a mesh that is not a mesh light.
  std::optional<Emission> emission;
};

// The change flags of a mesh given whole, with its instances, as a device first
// receives it. kPoints is not among them: kTopology gives the points too.
inline constexpr contract::prim::ChangeFlags kWholeMesh =
    contract::prim::ChangeFlags::kPlacement |
    contract::prim::ChangeFlags::kTopology |
    contract::prim::ChangeFlags::kPrimvars |
    contract::prim::ChangeFlags::kMaterials |
    contract::prim::ChangeFlags::kEmission;

// The change flags that name each group of members of a mesh's host copy and of
// its instances, as contract::prim::UpdatedPrototype lists them. A change gives
// a group when it has any of the group's flags. An update's view points only at
// the groups it gives, so a device copies only what changed.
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
// The one grouping of a mesh's members. The mesh prim frees by it what did not
// change, and the change set's builder leaves the same groups out.
inline constexpr MeshMemberFlags kMeshMembers{};

// An IES profile: a measured table of how bright a lamp is in each direction
// (src/render/frontend/delegate/ies_profile.h). It is the host copy behind
// contract::prim::IesProfile, in type C photometry.
struct IesProfile {
  // The vertical angles, ascending, within 0 and π. The angle 0 is the
  // profile's nadir, straight down from the lamp.
  HostBuffer<base::quantity::Radians<float>> vertical_angles;
  // The horizontal angles, ascending, within 0 and 2π.
  HostBuffer<base::quantity::Radians<float>> horizontal_angles;
  // The luminous intensity at each pair of angles: one value per vertical
  // angle, for one horizontal angle after another.
  HostBuffer<base::quantity::Candelas<float>> candelas;
  // Its mean intensity over the sphere. A profile whose vertical angles end
  // by about 95.7° takes the mean over the hemisphere
  // (src/render/frontend/delegate/ies_profile.h).
  base::quantity::Candelas<float> power{0.0F};
  // With kNormalized, what the profile gives is divided by `power`. So it
  // shapes the light without changing its power (shaping:ies:normalize).
  Normalization normalization = Normalization::kUnnormalized;
  // Its TILT data, which gives each instance of its light a tilt factor. It is
  // none for TILT=NONE (include/umbra/render/frontend/ies/ies_tilt.h).
  std::optional<ies::IesTilt> tilt;
};

// A light: an emitter of one of six shapes, or a portal. It is the host copy
// behind contract::prim::Light, whose members say their axes and units in full.
// See include/umbra/render/frontend/delegate/light.h for its emission, and
// include/umbra/render/backend/light/light_shapes.h for its shapes.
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
  // An opening that the dome lights that target it shine through. It emits
  // nothing, and no device samples with it
  // (include/umbra/contract/prim/light.h). It holds no pointer, so it is the
  // device's own type.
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
  // Whether its emission is divided by its size: its area, or for a distant
  // light a number that its angle gives, so that a larger light gives no more
  // light (include/umbra/render/frontend/delegate/light.h).
  Normalization normalization = Normalization::kUnnormalized;
  // The color it emits, in ACEScg.
  Color color{.rgb = {1.0F, 1.0F, 1.0F}};
  // The temperature of the blackbody that multiplies its color, if any.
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

// A camera: the host copy behind contract::prim::Camera. Its members describe a
// real camera, with a film and a lens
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

// Adds the bytes `mesh` holds to `bytes`, by kind: its points, its indices, and
// the values of its primvars and normals. The session calls every AddBytes as
// the commit starts, for the frame's statistics.
void AddBytes(const Mesh& mesh, contract::metric::HostCopyStatistics& bytes);
// Adds the bytes `instances` hold to `bytes`: their transforms, and the
// values of their primvars.
void AddBytes(std::span<const Instance> instances,
              contract::metric::HostCopyStatistics& bytes);
// Adds the bytes `instances` hold to `bytes`, as for a mesh's instances.
void AddBytes(std::span<const LightInstance> instances,
              contract::metric::HostCopyStatistics& bytes);
// Adds the bytes `light` holds to `bytes`: the light itself, its arrays, its
// strings and its instances.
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
