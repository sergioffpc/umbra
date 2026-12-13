# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(OpenQMC CONFIG REQUIRED)
# Imath, which this module still names directly until the migration to
# umbra::math reaches it
# (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
find_package(Imath 3.2 CONFIG REQUIRED)

umbra_add_module(
  device
  SOURCES
  accel_update.cc
  base_color.cc
  camera_rays.cc
  change_set_check.cc
  check_prototype.cc
  check_replaced_prims.cc
  check_state.cc
  device.cc
  device_threads.cc
  film.cc
  held_prims.cc
  host_film.cc
  image.cc
  pass_counter.cc
  pass_ranges.cc
  product_passes.cc
  DEPENDS
  core
  math
  LINK
  Imath::Imath
  OpenQMC::OpenQMC)

# The single-source code, compiled by nvcc too, though nothing runs it yet:
# a kernel that calls it, built and never linked. std::array's members are
# constexpr host functions, which device code calls under
# --expt-relaxed-constexpr.
if(UMBRA_GPU_ENABLED)
  add_library(umbra_device_kernels OBJECT single_source_check.cu)
  target_include_directories(umbra_device_kernels PRIVATE
                             "${PROJECT_SOURCE_DIR}/include")
  target_link_libraries(umbra_device_kernels PRIVATE Imath::Imath
                                                     OpenQMC::OpenQMC)
  target_compile_options(umbra_device_kernels PRIVATE
                         --expt-relaxed-constexpr -Werror=all-warnings)
endif()
