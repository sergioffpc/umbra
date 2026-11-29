// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a launch of the placeholder integrator's programs reads, as the host
// writes it and the programs (placeholder.cu) read it: plain data, with the
// GPU's addresses as integers, so that the same bytes mean the same thing
// to clang's host code and to nvcc's device code. The host writes it into
// the GPU's memory once per render product; OptiX copies it into the
// programs' constant memory at each launch. See pipeline.h for how a launch
// runs the programs.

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

// The parameters of a launch, which renders a batch of tiles: one thread per
// pixel of a tile, one tile per layer of the launch. The launch index
// (x, y, z) is the pixel (x, y) of the tile `tiles[z]`, from its top-left
// corner; threads past a tile's right or bottom edge do nothing.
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
  // The tiles of the launch: a device::PixelWindow each, as many as the
  // launch's depth, in pixels of the image.
  CUdeviceptr tiles = 0;
  // The film: `layout.floats` floats, each plane laid out as its render
  // buffer.
  CUdeviceptr film = 0;
  // Where each render var's plane lies in the film, and its channels
  // (include/umbra/device/film.h).
  device::FilmLayout layout;
  // The data window, which the film covers.
  device::PixelWindow window;
  // The samples each pixel averages; 0 is taken as 1.
  std::uint32_t samples_per_pixel = 1;
};

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_GPU_BACKEND_LAUNCH_H_
