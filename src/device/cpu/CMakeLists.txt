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

# The workers of a render are tasks of a tbb::task_group, a class of oneTBB
# whose task classes have virtual functions that libtbb calls. Under the hidden
# visibility of Release, whole-program vtables take those classes for umbra's
# own, and break them: the group's wait returns before its tasks have run (see
# cmake/UmbraCompiler.cmake). The files that name the group keep the default
# visibility, as the bridges do.
set_source_files_properties(
  zone_render.cc split_image_tiles.cc
  TARGET_DIRECTORY umbra_device_cpu
  PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Release>:-fvisibility=default>")
