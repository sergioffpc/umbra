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
  proto.cc
  render.cc
  stages.cc
  trace.cc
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
  render::backend::integrator
  render::backend::light
  render::backend::material
  render::backend::pixel
  render::backend::sampler
  render::backend::spectrum)

# Prototype of issue 1406.
target_link_libraries(umbra_device_cpu PRIVATE /opt/umbra/lib/libPtex.so /opt/umbra/lib/libOpenImageIO.so /opt/umbra/lib/libOpenImageIO_Util.so)
target_compile_options(
  umbra_device_cpu PRIVATE -Wno-everything)
