# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Imath, the math framework, called directly by every module
# (docs/adr/0019-imath-is-the-math-framework.md).
find_package(Imath 3.2 CONFIG REQUIRED)

find_package(OpenQMC CONFIG REQUIRED)

# Header-only: the placeholder integrator, over every other rendering
# module.
umbra_add_module(
  integrator
  DEPENDS
  camera
  core
  device
  film
  light
  math
  sampling
  LINK
  Imath::Imath)

# The single-source code, compiled by nvcc too, though nothing runs it yet:
# a kernel that calls it, built and never linked. std::array's members are
# constexpr host functions, which device code calls under
# --expt-relaxed-constexpr.
if(UMBRA_GPU_ENABLED)
  add_library(umbra_integrator_kernels OBJECT single_source_check.cu)
  target_include_directories(umbra_integrator_kernels PRIVATE
                             "${PROJECT_SOURCE_DIR}/include")
  target_link_libraries(umbra_integrator_kernels PRIVATE Imath::Imath
                                                         OpenQMC::OpenQMC)
  target_compile_options(umbra_integrator_kernels PRIVATE
                         --expt-relaxed-constexpr -Werror=all-warnings)
endif()
