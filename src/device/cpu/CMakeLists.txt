# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  device/cpu
  SOURCES
  arena.cc
  bvh.cc
  commit.cc
  commit_log.cc
  copies.cc
  cpu_device.cc
  embree_memory.cc
  estimate.cc
  render.cc
  split_image_tiles.cc
  stages.cc
  trace.cc
  zone_render.cc
  DEPENDS
  base::bridge::embree
  base::colorimetry
  base::core
  base::diagnostic
  base::identity
  base::machine
  base::math
  base::quantity
  base::thread
  contract::film
  contract::metric
  contract::pass
  contract::prim
  contract::product
  device::memory
  device::pipeline
  render::backend::camera
  render::backend::density
  render::backend::guiding
  render::backend::integrator
  render::backend::light
  render::backend::material
  render::backend::pixel
  render::backend::sampler
  render::backend::spectrum)

# The files that include oneTBB, directly or through arena.h and zone_work.h,
# keep the default visibility in Release (see umbra_keep_default_visibility in
# cmake/UmbraModules.cmake).
umbra_keep_default_visibility(
  umbra_device_cpu
  arena.cc
  commit.cc
  cpu_device.cc
  render.cc
  split_image_tiles.cc
  zone_render.cc)
