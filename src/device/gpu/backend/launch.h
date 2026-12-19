// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The parameters that a launch of the placeholder integrator's programs
// reads. The host writes them, and the programs (placeholder.cu) read them.
// They are plain data, with the GPU's addresses as integers. The same bytes
// thus mean the same thing to clang's host code and to nvcc's device code.
//
// Each launch renders one batch of sample passes. Before it, the host writes
// the parameters into the GPU's memory. OptiX copies them into the programs'
// constant memory. See pipeline.h for how a launch runs the programs.

#pragma once

#include <optix_types.h>

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/product/image.h"
#include "umbra/render/backend/camera/camera_rays.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// Where the materials of a prototype lie in the GPU's memory. The
// closest-hit program of triangles reads them by the prototype's id. It finds
// there the material of the triangle a ray meets. contract::prim::Prototype
// gives what each array holds.
struct PrototypeMaterials {
  // Its materials, a contract::prim::MaterialId each.
  CUdeviceptr materials = 0;
  std::uint32_t material_count = 0;
  // The index into `materials` of each triangle's material, a std::uint32_t
  // each. None when every triangle has the first material.
  CUdeviceptr triangle_materials = 0;
  std::uint32_t triangle_count = 0;
};

// The parameters of a launch, which renders a batch of sample passes over
// the whole data window. The launch runs one thread per pixel. The launch
// index (x, y) is the pixel (x, y) from the window's top-left corner. Each
// thread draws one sample per pass of the batch. It folds their mean into
// the pixel's running mean.
struct LaunchParams {
  // The camera model of the product's camera. It makes each sample's ray
  // (include/umbra/render/backend/camera/camera_rays.h).
  render::backend::camera::CameraModel camera;
  // The IAS, the BVH over the instances. 0 when it is empty.
  OptixTraversableHandle top = 0;
  // The sampler's cache, which the ray generation program draws its samples
  // from. It holds kSamplerCacheSize bytes, written once per device
  // (include/umbra/render/backend/sampler/sampler.h).
  CUdeviceptr sampler_cache = 0;
  // The spectral tables, a render::backend::spectrum::SpectralTables, written
  // once per device (include/umbra/render/backend/spectrum/spectral_tables.h).
  CUdeviceptr spectral_tables = 0;
  // The shape of each light, by light id, a render::backend::light::LightShape
  // each. A light without a shape has zeros. The intersection program indexes
  // the array with the instance id, which is the light's id.
  CUdeviceptr light_shapes = 0;
  // The color of each light, by light id, a base::colorimetry::Color each. The
  // closest-hit program of lights' shapes indexes it with the instance id.
  CUdeviceptr light_colors = 0;
  // The materials of each prototype, by prototype id, a PrototypeMaterials
  // each. The closest-hit program of triangles indexes it with the instance
  // id, which is the prototype's id.
  CUdeviceptr prototype_materials = 0;
  std::uint32_t prototype_count = 0;
  // The base color of each material, by material id, a base::colorimetry::Color
  // each (include/umbra/render/backend/material/base_color.h).
  CUdeviceptr base_colors = 0;
  std::uint32_t base_color_count = 0;
  // The device film: `layout.floats` floats. Each plane is laid out as its
  // render buffer.
  CUdeviceptr film = 0;
  // Where each render var's plane lies in the device film, and its channels
  // (include/umbra/contract/film/film_layout.h).
  contract::film::FilmLayout layout;
  // The data window, which the device film covers and the launch spans.
  contract::product::PixelWindow window;
  // The frame's number in the run. The samples are drawn by it
  // (contract::product::FrameParameters).
  base::quantity::FrameIndex frame;
  // The passes of the batch. Each pixel draws one sample per pass.
  contract::film::PassBatch passes{};
  // The passes the device film holds before the batch. When it is 0, every
  // pixel's count is 0, whatever the count plane holds (see AccumulatePixel
  // in include/umbra/render/backend/pixel/accumulation.h).
  base::quantity::PassCount rendered;
  // The samples the launch drops as not finite, an unsigned long long that
  // the threads add to atomically. The host zeroes it before each launch,
  // and reads it after (include/umbra/render/backend/integrator/pixel_sums.h).
  CUdeviceptr dropped = 0;
};

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
