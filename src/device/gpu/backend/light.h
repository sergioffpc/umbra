// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Lights and cameras as a GPU holds them.
//
// A light with a shape (sphere, rect, disk, cylinder) has a GAS of its own.
// The GAS holds one custom primitive, a box that bounds the shape in the
// light's space. The IAS holds the GAS once per instance of the light, as it
// does a prototype's GAS. OptiX enters the box and runs the intersection
// program, which meets the exact shape. See
// include/umbra/render/backend/light/light_shapes.h for the shapes and their
// intersection, and pipeline.h for custom primitives.
//
// A light's emission is its luminance times its color. The luminance, in
// nits, is
//
//   L = intensity · 2ᴱ
//
// with E the light's exposure in stops. See
// include/umbra/render/frontend/delegate/light.h for the units of light. A GPU
// joins the lights' emitters into one table, as a CPU does, and its paths
// draw lights from it (include/umbra/render/backend/light/emitter.h).
// light_record.h owns what a program reads of a light's parameters.

#pragma once

#include <driver_types.h>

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
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_shapes.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// A light in a GPU's memory. It holds the light's parameters, its
// placements and the tilt factor of each. A light with a shape also has its
// GAS, and the records of its instances in the IAS.
struct GpuLight {
  // The light's id among the lights, and its instance id in the IAS.
  contract::prim::LightId id{};
  // The light's path, for the messages.
  std::string path;
  // The light's LightRecord (light_record.h).
  base::bridge::cuda::DeviceBuffer record;
  // The light's light-to-world transforms, a key range per instance.
  HeldPlacements placements;
  // A float per instance, in the order of the placements. Each scales the
  // instance's emission.
  base::bridge::cuda::DeviceBuffer tilt_factors;
  // The light's shape, when rays meet it. The GAS bounds it. A distant
  // light, a dome or a portal has none.
  std::optional<render::backend::light::LightShape> shape;
  // The light's color, linear RGB in ACEScg. A ray that meets the shape
  // sees it.
  base::colorimetry::Color color;
  // The GAS of the shape's box, or none when the light has no shape.
  AccelStructure gas;
  // The records of the light's instances in the IAS, pointing to `gas`.
  InstanceRecords instances;
  // The index among the light's instances of the instance of each record,
  // in the order of the records. A hit on a record thus finds its emitter.
  std::vector<std::uint32_t> record_instances;
  // An emitter per instance, in the order of the instances, unless the
  // light is a portal (include/umbra/render/backend/light/emitter.h). The
  // commit joins every light's emitters into the device's table.
  render::backend::light::EmitterArrays emitters;
};

// Uploads `light`, and makes its emitters. When the light has a shape, also
// builds its GAS and the records of its instances. Waits for all of it, so
// `light` may end when UploadLight returns. A light is uploaded whole at each
// update.
[[nodiscard]] Result<GpuLight> UploadLight(const contract::prim::Light& light,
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
// contract::prim::Camera (include/umbra/contract/prim/camera.h) for each, and
// include/umbra/render/backend/camera/camera_rays.h for the camera model they
// make.
struct CameraRecord {
  // Perspective or orthographic.
  contract::prim::Projection projection =
      contract::prim::Projection::kPerspective;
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
  contract::prim::Camera parameters;
  // The camera's transforms, one per motion sample, owned here. They are
  // what the camera_to_world of `parameters` viewed.
  std::vector<base::math::Transformd<base::math::Camera, base::math::World>>
      camera_to_world;
};

// The camera that `held` holds, as the host made it. Its camera_to_world
// is a view of the keys of `held`. ViewOf is cheap. Its result is valid
// while `held` is.
[[nodiscard]] contract::prim::Camera ViewOf(
    const GpuCamera& held UMBRA_LIFETIMEBOUND);

// Uploads `camera`, and keeps a host copy of it. The upload is queued on
// `stream`. The commit waits for the stream before `camera` ends.
[[nodiscard]] Result<GpuCamera> UploadCamera(
    const contract::prim::Camera& camera, cudaStream_t stream);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
