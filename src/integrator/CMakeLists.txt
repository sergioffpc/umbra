# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(OpenQMC CONFIG REQUIRED)

# Header-only: direct light and the placeholder integrator. It uses every other
# rendering module.
umbra_add_module(
  integrator
  DEPENDS
  camera
  core
  device
  film
  light
  material
  math
  sampling
  spectrum)

# The single-source code, compiled by nvcc too, though nothing runs it yet:
# a kernel that calls it, built and never linked. std::array's members are
# constexpr host functions, which device code calls under
# --expt-relaxed-constexpr.
if(UMBRA_GPU_ENABLED)
  # Imath, under umbra::math, whose headers the kernel compiles.
  find_package(Imath 3.2 CONFIG REQUIRED)
  add_library(umbra_integrator_kernels OBJECT single_source_check.cu)
  target_include_directories(umbra_integrator_kernels PRIVATE
                             "${PROJECT_SOURCE_DIR}/include")
  target_link_libraries(umbra_integrator_kernels PRIVATE Imath::Imath
                                                         OpenQMC::OpenQMC)
  target_compile_options(umbra_integrator_kernels PRIVATE
                         --expt-relaxed-constexpr -Werror=all-warnings)
endif()
