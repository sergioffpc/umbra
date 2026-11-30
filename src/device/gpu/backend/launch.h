// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a launch of the placeholder integrator's programs reads, as the host
// writes it and the programs (placeholder.cu) read it: plain data, with the
// GPU's addresses as integers, so that the same bytes mean the same thing
// to clang's host code and to nvcc's device code. The host writes it into
// the GPU's memory before each launch, which renders one batch of sample
// passes; OptiX copies it into the programs' constant memory. See
// pipeline.h for how a launch runs the programs.

#ifndef UMBRA_DEVICE_GPU_BACKEND_LAUNCH_H_
#define UMBRA_DEVICE_GPU_BACKEND_LAUNCH_H_

#include <optix_types.h>

#include <cstdint>

#include "umbra/core/safety.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/film.h"
#include "umbra/device/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// Where the materials of a prototype lie in the GPU's memory, which the
// closest-hit program of triangles reads by the prototype's id to find the
// material of the triangle a ray meets (device::Prototype gives what each
// array holds).
struct PrototypeMaterials {
  // Its materials, a device::MaterialId each.
  CUdeviceptr materials = 0;
  std::uint32_t material_count = 0;
  // The index into `materials` of each triangle's material, a std::uint32_t
  // each; none when every triangle has the first.
  CUdeviceptr triangle_materials = 0;
  std::uint32_t triangle_count = 0;
};

// The parameters of a launch, which renders a batch of sample passes over
// the whole data window: one thread per pixel, the launch index (x, y) the
// pixel (x, y) from the window's top-left corner, which draws one sample
// per pass of the batch and takes their mean into its running mean.
struct LaunchParams {
  // The camera model of the product's camera, which makes each sample's ray
  // (include/umbra/device/camera_rays.h).
  device::CameraModel camera;
  // The IAS; 0 when it is empty.
  OptixTraversableHandle top = 0;
  // The sampler's cache, which the ray generation program draws its samples
  // from: kSamplerCacheSize bytes, written once per device
  // (include/umbra/device/sampler.h).
  CUdeviceptr sampler_cache = 0;
  // The shape of each light, by light id: a device::LightShape each, zeros
  // for a light without one. The intersection program indexes it with the
  // instance id, which is the light's id.
  CUdeviceptr light_shapes = 0;
  // The color of each light, by light id, an Imath::V3f each, which the
  // closest-hit program of lights' shapes indexes with the instance id.
  CUdeviceptr light_colors = 0;
  // The materials of each prototype, by prototype id, a PrototypeMaterials
  // each, which the closest-hit program of triangles indexes with the
  // instance id, the prototype's id.
  CUdeviceptr prototype_materials = 0;
  std::uint32_t prototype_count = 0;
  // The base color of each material, by material id, an Imath::V3f each
  // (include/umbra/device/base_color.h).
  CUdeviceptr base_colors = 0;
  std::uint32_t base_color_count = 0;
  // The tables of the lights (include/umbra/device/light_tables.h): a
  // device::LightEmission per light id, a device::LightInstance per
  // instance and an Imath::M44f per motion sample, with their counts.
  CUdeviceptr light_emissions = 0;
  std::uint32_t light_emission_count = 0;
  CUdeviceptr light_instances = 0;
  std::uint32_t light_instance_count = 0;
  CUdeviceptr light_keys = 0;
  std::uint32_t light_key_count = 0;
  // The film: `layout.floats` floats, each plane laid out as its render
  // buffer.
  CUdeviceptr film = 0;
  // Where each render var's plane lies in the film, and its channels
  // (include/umbra/device/film.h).
  device::FilmLayout layout;
  // The data window, which the film covers and the launch spans.
  device::PixelWindow window;
  // The passes of the batch: each pixel draws one sample per pass.
  device::PassBatch passes{};
  // The passes the film holds before the batch: n of its running means.
  std::uint64_t rendered = 0;
};

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_GPU_BACKEND_LAUNCH_H_
