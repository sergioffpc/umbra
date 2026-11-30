// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Lights and cameras as a GPU holds them. A light with a shape (sphere,
// rect, disk, cylinder) has a GAS of its own, of one custom primitive that
// bounds the shape in the light's space, which the IAS holds once per
// instance of the light, as it holds a prototype's. OptiX enters the box
// and runs the intersection program, which meets the exact shape
// (see include/umbra/device/light_shapes.h for the shapes and their
// intersection, and pipeline.h for custom primitives). A light's emission
// is its luminance L = intensity · 2ᴱ, in nits, E its exposure in stops, times
// its color (see src/delegate/light.h for the units of light). A GPU holds
// it, and what the integrator reads of it, in the tables of the lights
// (include/umbra/device/light_tables.h).

#ifndef UMBRA_DEVICE_GPU_BACKEND_LIGHT_H_
#define UMBRA_DEVICE_GPU_BACKEND_LIGHT_H_

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>
#include <driver_types.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "accel.h"
#include "held.h"
#include "instances.h"
#include "support.h"
#include "umbra/core/safety.h"
#include "umbra/device/light_shapes.h"
#include "umbra/device/light_tables.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/cuda/owners.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The texture id of a light that has no texture: the largest id, which no
// texture has.
inline constexpr std::uint32_t kNoTexture = ~std::uint32_t{0};

// A light's parameters, in a GPU's memory: device::Light without its
// variant and spans, in plain fields a program can read. See device::Light
// (include/umbra/device/render_data.h) for each field's meaning and units.
struct LightRecord {
  // The index of its shape in device::Light::Shape.
  std::uint32_t shape = 0;
  // The texture of a rect or a dome, or kNoTexture.
  std::uint32_t texture = kNoTexture;
  // Whether its emission is divided by its area, or a distant light's by
  // its solid angle.
  device::Normalization normalization = device::Normalization::kUnnormalized;
  // How a dome's texture maps onto directions; unused by other shapes.
  device::DomeTextureFormat dome_format = device::DomeTextureFormat::kAutomatic;
  // In meters: the radius of a sphere or a disk, the width and height of a
  // rect or a portal, the length and radius of a cylinder; in degrees, the
  // angle a distant light subtends. A size the shape lacks is 0.
  std::array<float, 2> size{};
  // Its luminance before its color and exposure, in nits.
  float intensity = 1.0F;
  // The power of 2 that scales its intensity, in stops.
  float exposure = 0.0F;
  // The color it emits, in ACEScg.
  std::array<float, 3> color{};
  // The temperature of the blackbody that multiplies its color, in kelvin;
  // 0 for none.
  float color_temperature = 0.0F;
  // The half-angle of its cone around its -Z axis, in degrees; 180 for no
  // cone.
  float cone_angle = 180.0F;
  // The number of its placements.
  std::uint32_t instance_count = 0;
  // A dome's orientation, as RowsOf gives it.
  std::array<float, 12> orientation{};
};

// A light in a GPU's memory: its parameters, its placements, the tilt
// factor of each, and, for a light with a shape, its GAS and the records of
// its instances in the IAS.
struct GpuLight {
  // Its id among the lights: its instance id in the IAS.
  device::LightId id{};
  // For the messages.
  std::string path;
  // Its LightRecord.
  ext::cuda::DeviceBuffer record;
  // Its light-to-world transforms, a key range per instance.
  HeldPlacements placements;
  // A float per instance, in the order of its placements, which scales its
  // emission.
  ext::cuda::DeviceBuffer tilt_factors;
  // Its shape, when rays meet it, which its GAS bounds; none for a distant
  // light, a dome or a portal.
  std::optional<device::LightShape> shape;
  // Its color, linear RGB in ACEScg: the albedo of its shape.
  Imath::V3f color{0.0F};
  // What it emits, and the motion samples of its instances, which the
  // device lays out into the tables of the lights at each commit
  // (include/umbra/device/light_tables.h).
  device::HeldEmission emission;
  // The GAS of its shape's box; none when it has no shape.
  AccelStructure gas;
  // The records of its instances in the IAS, pointing to `gas`.
  InstanceRecords instances;
};

// Uploads `light` and, when it has a shape, builds its GAS and the records
// of its instances; waits for it all, so `light` may end when it returns.
// A light is uploaded whole at each update.
[[nodiscard]] Result<GpuLight> UploadLight(const device::Light& light,
                                           const Gpu& gpu);

// The records `held` adds to the IAS: none when it has no shape.
[[nodiscard]] std::uint32_t InstanceCount(const GpuLight& held);

// Copies the records of `held` into `input`, an array of OptixInstance, from
// the record `first` on.
[[nodiscard]] Result<void> CopyInstances(const GpuLight& held,
                                         ext::cuda::DeviceBuffer& input,
                                         std::uint32_t first,
                                         cudaStream_t stream);

// A camera's parameters, in a GPU's memory, in float, every length in
// meters. See device::Camera (include/umbra/device/render_data.h) for each,
// and include/umbra/device/camera_rays.h for the camera model they make.
struct CameraRecord {
  // Perspective or orthographic.
  device::Projection projection = device::Projection::kPerspective;
  // From the lens to the film for an object at infinity.
  float focal_length = 0.0F;
  // The film's size, horizontal then vertical.
  std::array<float, 2> aperture{};
  // The film's shift from the lens's axis, horizontal then vertical.
  std::array<float, 2> aperture_offset{};
  // The near and far clipping distances along the camera's -Z axis.
  std::array<float, 2> clipping_range{};
  // The lens's f-number; 0 for a pinhole.
  float f_stop = 0.0F;
  // The distance to the plane in focus.
  float focus_distance = 0.0F;
};

// A camera in a GPU's memory: its parameters and its camera-to-world keys,
// and the host's copy of them, which the camera model of each render
// product is made from.
struct GpuCamera {
  // Its CameraRecord.
  ext::cuda::DeviceBuffer record;
  // Its camera-to-world keys, as one instance.
  HeldPlacements placements;
  // The camera, without its path, its camera_to_world empty: those are
  // views into the change set, which ends with the commit.
  device::Camera parameters;
  // Its camera-to-world transforms, one per motion sample, owned: what
  // parameters' camera_to_world viewed.
  std::vector<Imath::M44d> camera_to_world;
};

// The camera `held` holds, as the host made it, its camera_to_world a view
// of `held`'s keys: cheap, and valid while `held` is.
[[nodiscard]] device::Camera ViewOf(const GpuCamera& held UMBRA_LIFETIMEBOUND);

// Uploads `camera`, and keeps a host copy of it. Queued on `stream`; the
// commit waits for the stream before `camera` ends.
[[nodiscard]] Result<GpuCamera> UploadCamera(const device::Camera& camera,
                                             cudaStream_t stream);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_GPU_BACKEND_LIGHT_H_
