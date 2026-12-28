# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(OpenQMC CONFIG REQUIRED)

# Header-only: the path tracer's steps, which both devices call. It uses every
# other rendering module.
umbra_add_module(
  render/backend/integrator
  DEPENDS
  base::colorimetry
  base::core
  base::math
  base::quantity
  contract::film
  contract::pass
  contract::product
  render::backend::camera
  render::backend::density
  render::backend::guiding
  render::backend::light
  render::backend::material
  render::backend::pixel
  render::backend::sampler
  render::backend::spectrum)

# The single-source code that no GPU program calls, compiled by nvcc too:
# kernels that call it, built and never linked. std::array's members are
# constexpr host functions, which device code calls under
# --expt-relaxed-constexpr.
if(UMBRA_GPU_ENABLED)
  # Imath, under umbra::base::math, whose headers the kernel compiles.
  find_package(Imath 3.2 CONFIG REQUIRED)
  add_library(umbra_render_backend_integrator_kernels OBJECT
              single_source_check.cu)
  target_include_directories(umbra_render_backend_integrator_kernels PRIVATE
                             "${PROJECT_SOURCE_DIR}/include")
  target_link_libraries(umbra_render_backend_integrator_kernels PRIVATE
                        Imath::Imath OpenQMC::OpenQMC)
  target_compile_options(umbra_render_backend_integrator_kernels PRIVATE
                         --expt-relaxed-constexpr -Werror=all-warnings)
endif()
