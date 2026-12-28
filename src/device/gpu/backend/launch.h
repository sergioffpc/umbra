// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The parameters that every launch of a step reads: the camera, where the
// tables of the scene and the frame's guiding field lie in the GPU's memory,
// and which pixels and passes to render.
// pipeline.h says what a launch is.
//
// A thread of a launch gets no arguments. It knows its own number, and it can
// read one block of memory that all threads share, the launch parameters. The
// host fills in the block once per step, and writes it into the GPU's memory.
// At each launch, OptiX copies it into the programs' constant memory. That is
// memory which no thread can change while the launch runs, and which the GPU
// reads fast. Every stage of the step reads the same block. What changes from
// one stage to the next, the wave and its bounce, lies in the paths'
// WaveControl (paths.h).
//
// A CUdeviceptr is an address in the GPU's memory, held as an integer. The host
// cannot follow it, and only passes it on. The block is plain data. So its
// bytes mean the same to clang, which compiles the host's code, and to nvcc,
// which compiles the GPU's programs (wavefront.cu).

#pragma once

#include <optix_types.h>

#include <cstdint>

#include "learning.h"
#include "paths.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/light/emitter.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// Where the materials of a prototype lie in the GPU's memory. The
// closest-hit program of triangles reads them by the prototype's id. It finds
// there the material of the triangle that a ray meets. See
// contract::prim::Prototype (include/umbra/contract/prim/prototype.h) for what
// each array holds.
struct PrototypeMaterials {
  // Its materials, a contract::prim::MaterialId each.
  CUdeviceptr materials = 0;
  std::uint32_t material_count = 0;
  // The index into `materials` of each triangle's material, a std::uint32_t
  // each. None when every triangle has the first material.
  CUdeviceptr triangle_materials = 0;
  std::uint32_t triangle_count = 0;
};

// Where the table of emitters lies in the GPU's memory. An emitter is one
// instance of a light (include/umbra/render/backend/light/emitter.h). A program
// views the arrays as a light::EmitterTable.
struct EmitterAddresses {
  // A light::Emitter per emitter.
  CUdeviceptr emitters = 0;
  // The count of emitters.
  std::uint32_t emitter_count = 0;
  // A light::Placement per motion sample of each emitter.
  CUdeviceptr placements = 0;
  // The count of placements, over every emitter.
  std::uint32_t placement_count = 0;
  // The running sums of the emitters' probabilities, a float each. A path
  // draws an emitter by searching them. None when no emitter has power.
  CUdeviceptr cumulative = 0;
  // The count of running sums: one per emitter, or none.
  std::uint32_t cumulative_count = 0;
  // The indices of the infinite emitters that a ray leaving the scene sees.
  CUdeviceptr infinite = 0;
  // The count of infinite emitters.
  std::uint32_t infinite_count = 0;
  // The sphere around the scene.
  render::backend::light::SceneSphere scene;
};

// The parameters of the launches of a step: some sample passes of the pixels
// of a zone.
struct LaunchParams {
  // The camera model of the product's camera. It makes each sample's ray
  // (include/umbra/render/backend/camera/camera_rays.h).
  render::backend::camera::CameraModel camera;
  // The IAS, the BVH over every instance of the scene, where each ray starts
  // its walk (pipeline.h). 0 when the scene is empty.
  OptixTraversableHandle top = 0;
  // The sampler's cache, a table from which a path draws its random numbers.
  // It holds kSamplerCacheSize bytes, written once per device
  // (include/umbra/render/backend/sampler/sampler.h).
  CUdeviceptr sampler_cache = 0;
  // The spectral tables, which turn colors into spectra and back: a
  // render::backend::spectrum::SpectralTables, written once per device
  // (include/umbra/render/backend/spectrum/spectral_tables.h).
  CUdeviceptr spectral_tables = 0;
  // The shape of each light, by light id, a render::backend::light::LightShape
  // each. A light without a shape has zeros. The intersection program indexes
  // the array with the instance id, which is the light's id.
  CUdeviceptr light_shapes = 0;
  // The color of each light, by light id, a base::colorimetry::Color each. A
  // camera ray that meets a light's shape takes it as its albedo.
  CUdeviceptr light_colors = 0;
  // The materials of each prototype, by prototype id, a PrototypeMaterials
  // each. A hit on a prototype finds its base color through them.
  CUdeviceptr prototype_materials = 0;
  // The box of each prototype's points in object space, by prototype id, a
  // base::math::Boxf<base::math::Object> each. It gives the reach of a point
  // that a ray meets, which says how far off the surface the next ray starts
  // (include/umbra/base/math/reach.h).
  CUdeviceptr prototype_boxes = 0;
  std::uint32_t prototype_count = 0;
  // The base color of each material, by material id, a base::colorimetry::Color
  // each (include/umbra/render/backend/material/base_color.h).
  CUdeviceptr base_colors = 0;
  std::uint32_t base_color_count = 0;
  // The emitter of each instance of the IAS, by the instance's index, a
  // std::uint32_t each. Only the instances of lights read theirs.
  CUdeviceptr instance_emitters = 0;
  // The emitters that the lights sample.
  EmitterAddresses emitters;
  // The frame's guiding field, a render::backend::guiding::GuidingField whose
  // arrays lie in the GPU's memory (field.h), or 0 for none. With a field,
  // each bounce draws its direction from the BSDF and the field together
  // (include/umbra/render/backend/integrator/guided_bsdf.h).
  CUdeviceptr field = 0;
  // The device film, the image that this device averages: `layout.floats`
  // floats. Each plane is laid out as its render buffer.
  CUdeviceptr film = 0;
  // Where each render var's plane lies in the device film, and its channels
  // (include/umbra/contract/film/film_layout.h).
  contract::film::FilmLayout layout;
  // The data window, which the device film covers.
  contract::product::PixelWindow window;
  // The table of the product's image tiles, an ImageTileSpan each, in the
  // image tile order (zone_pixels.h).
  CUdeviceptr image_tiles = 0;
  std::uint32_t image_tile_count = 0;
  // The frame's number in the run. The samples are drawn by it
  // (contract::product::FrameParameters).
  base::quantity::FrameIndex frame;
  // The zone of the step, whose image tiles lie in `image_tiles`, and the
  // pixels of those image tiles.
  contract::product::Zone zone;
  std::uint64_t zone_pixels = 0;
  // The passes of the step. Each pixel of the zone draws one sample per pass.
  contract::film::PassBatch passes{};
  // The paths and their queues.
  PathArrays paths;
  // Where a learning render keeps its records and its light samples, or
  // nothing in the render of an image (learning.h).
  LearningArrays learning;
};

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
