// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Lights and cameras as a GPU holds them.
//
// A light with a shape. A path may meet a lamp on its way, so rays have to find
// the lamp's shape: a sphere, a rect, a disk or a cylinder. A sphere made of
// triangles would show its corners, so the GPU keeps the exact shape. It gives
// OptiX a box around the shape, which OptiX calls a custom primitive. When a
// ray enters the box, OptiX runs the intersection program. The program computes
// where the ray meets the shape itself, if it does:
//
//        ┌───────────┐
//        │  ╭─────╮  │
//   ─────┼─▶●     │  │      enters the box, and meets the sphere: a hit
//        │  ╰─────╯  │
//   ─────┼───────────┼──▶   enters the box, and misses the sphere: no hit
//        └───────────┘
//
// The box is the one primitive of a GAS that belongs to the light, in the
// light's own space (pipeline.h). The IAS holds that GAS once per instance of
// the light, as it does a prototype's.
// include/umbra/render/backend/light/light_shapes.h has the shapes and their
// intersections.
//
// A light that paths draw. At each surface, a path also draws a point on a
// light (include/umbra/render/backend/integrator/direct_light.h). It draws from
// a table of emitters, one per instance of a light, but for portals, which emit
// nothing. A GPU joins the emitters of all lights into one table, as a CPU does
// (include/umbra/render/backend/light/emitter.h).
//
// How bright a light is. A light emits its luminance times its color. The
// luminance, in nits, is
//
//   L = intensity · 2ᴱ
//
// with E the light's exposure in stops, each of which doubles the light.
// include/umbra/render/frontend/delegate/light.h explains the units of light.
// light_record.h owns what a program reads of a light's parameters.

#pragma once

#include <driver_types.h>
#include <optix_types.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "accel.h"
#include "held.h"
#include "instances.h"
#include "launch.h"
#include "light_record.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_shapes.h"
#include "umbra/shared/metric/byte_range.h"
#include "umbra/shared/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// A light in a GPU's memory. It holds the light's parameters, its
// placements and the tilt factor of each. A light with a shape also has its
// GAS, and the records of its instances in the IAS.
struct GpuLight {
  // The light's id among the lights, and its instance id in the IAS.
  shared::prim::LightId id{};
  // The light's path, for the messages.
  std::string path;
  // The light's LightRecord (light_record.h).
  base::bridge::cuda::DeviceBuffer record;
  // The light's light-to-world transforms, a key range per instance.
  HeldPlacements placements;
  // A float per instance, in the order of the placements. Each scales the
  // instance's emission.
  base::bridge::cuda::DeviceBuffer tilt_factors;
  // The light's shape, when rays meet it, inside the box of the GAS. A distant
  // light, a dome or a portal has none.
  std::optional<render::backend::light::LightShape> shape;
  // The light's color, linear RGB in ACEScg. A ray that meets the shape
  // sees it.
  base::colorimetry::Color color;
  // The GAS of the shape's box, or none when the light has no shape.
  AccelStructure gas;
  // The records of the light's instances in the IAS, pointing to `gas`.
  InstanceRecords instances;
  // Which of the light's instances each record is of, by its index. The
  // records are still ones first, so their order is not that of the instances
  // and of their emitters. A hit on a record finds its emitter through this.
  std::vector<std::uint32_t> record_instances;
  // An emitter per instance, in the order of the instances, unless the
  // light is a portal (include/umbra/render/backend/light/emitter.h). The
  // commit joins every light's emitters into the device's table.
  render::backend::light::EmitterArrays emitters;
};

// The bytes that UploadLight would hold of `light`, by kind, with no upload:
// its record, its placements and tilt factors and, when it has a shape, its
// GAS, whose size OptiX gives on `context` without a build, and the records
// of its instances. Every one is known to the byte. Its emitters join the
// device's table, which belongs to no light. Fails when OptiX cannot size the
// GAS.
[[nodiscard]] Result<shared::metric::RangeByKind> EstimateLight(
    const shared::prim::Light& light, OptixDeviceContext context);

// Uploads `light`, and makes its emitters. When the light has a shape, also
// builds its GAS and the records of its instances. Waits for all of it, so
// `light` may end when UploadLight returns. A light is uploaded whole at each
// update.
[[nodiscard]] Result<GpuLight> UploadLight(const shared::prim::Light& light,
                                           const Gpu& gpu);

// The count of records `held` adds to the IAS: none when it has no shape.
[[nodiscard]] std::uint32_t InstanceCount(const GpuLight& held);

// Copies the records of `held` into `input`, an array of OptixInstance, from
// the record `first` on.
[[nodiscard]] Result<void> CopyInstances(
    const GpuLight& held, base::bridge::cuda::DeviceBuffer& input,
    std::uint32_t first, cudaStream_t stream);

// The table of emitters of every light, in a GPU's memory
// (include/umbra/render/backend/light/emitter.h).
struct HeldEmitters {
  // The arrays of the table, uploaded.
  base::bridge::cuda::DeviceBuffer emitters;
  base::bridge::cuda::DeviceBuffer placements;
  base::bridge::cuda::DeviceBuffer cumulative;
  base::bridge::cuda::DeviceBuffer infinite;
  // Where the arrays lie, and their counts, as the stages read them.
  EmitterAddresses table;
};

// Uploads the arrays of `arrays` into `held`, and points its table at them.
// The uploads are queued on `stream`. The caller waits for the stream
// before `arrays` ends.
[[nodiscard]] Result<void> UploadEmitters(
    const render::backend::light::EmitterArrays& arrays, HeldEmitters& held,
    cudaStream_t stream);

// A camera's parameters, in a GPU's memory, in float. See
// shared::prim::Camera (include/umbra/shared/prim/camera.h) for each, and
// include/umbra/render/backend/camera/camera_rays.h for the camera model they
// make.
struct CameraRecord {
  // Perspective or orthographic.
  shared::prim::Projection projection = shared::prim::Projection::kPerspective;
  // The distance from the lens to the film for an object at infinity.
  base::quantity::Meters<float> focal_length{0.0F};
  // The film's size, horizontal then vertical.
  std::array<base::quantity::Meters<float>, 2> aperture{};
  // The film's shift from the lens's axis, horizontal then vertical.
  std::array<base::quantity::Meters<float>, 2> aperture_offset{};
  // The near and far clipping distances, along the camera's -Z axis.
  std::array<base::quantity::Meters<float>, 2> clipping_range{};
  // The lens's f-number, or 0 for a pinhole.
  float f_stop = 0.0F;
  // The distance to the plane in focus.
  base::quantity::Meters<float> focus_distance{0.0F};
};
// A program reads the record as the host writes it.
static_assert(sizeof(CameraRecord) == 40);

// A camera in a GPU's memory: its parameters and its transform's keys. It
// keeps the host's copy of them too. The camera model of each render
// product is made from that copy.
struct GpuCamera {
  // The camera's CameraRecord.
  base::bridge::cuda::DeviceBuffer record;
  // The camera's transform's keys, as one instance.
  HeldPlacements placements;
  // The camera, without its path, and with camera_to_world empty. Those
  // two are views into the change set, which ends with the commit.
  shared::prim::Camera parameters;
  // The camera's transforms, one per motion sample, owned here. They are
  // what the camera_to_world of `parameters` viewed.
  std::vector<base::math::Transformd<base::math::Camera, base::math::World>>
      camera_to_world;
};

// The camera that `held` holds, as the host made it. Its camera_to_world
// is a view of the keys of `held`. ViewOf is cheap. Its result is valid
// while `held` is.
[[nodiscard]] shared::prim::Camera ViewOf(
    const GpuCamera& held UMBRA_LIFETIMEBOUND);

// The bytes that UploadCamera would hold of `camera`: its record and its
// transform's keys, known to the byte.
[[nodiscard]] shared::metric::RangeByKind EstimateCamera(
    const shared::prim::Camera& camera);

// Uploads `camera`, and keeps a host copy of it. The upload is queued on
// `stream`. The commit waits for the stream before `camera` ends.
[[nodiscard]] Result<GpuCamera> UploadCamera(const shared::prim::Camera& camera,
                                             cudaStream_t stream);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
