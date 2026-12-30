# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The GPU module, libumbra-gpu.so, which umbra loads at run time (see
# include/umbra/device/gpu/module.h). It calls the CUDA runtime and OptiX
# through their bridges, umbra::base::bridge::cuda and
# umbra::base::bridge::optix, which it
# links: the CUDA runtime is linked statically, so it needs no CUDA shared
# library, and optixInit loads the driver's OptiX runtime. It goes to lib/ of
# the build tree, next to bin/umbra.

find_package(Imath 3.2 CONFIG REQUIRED)
find_package(OpenQMC CONFIG REQUIRED)

umbra_add_loadable_module(umbra_device_gpu_backend
  SOURCES module.cc accel.cc device.cc estimate.cc field.cc held.cc
          instances.cc light.cc
          light_record.cc nvml.cc pipeline.cc prototype.cc render.cc rows.cc
          support.cc zone_pixels.cc
          # The decision to refit or rebuild a prototype's GAS, the base
          # color of each material, resolved as it is committed, the
          # emitters of each light and the tint of their color temperature,
          # made as it is committed, the camera
          # model, which the host makes for each render product, the film's
          # layout, which it plans for it, the image tiles, which it numbers
          # for it, the copy of the spectral tables,
          # which it uploads, and the words of the messages every device
          # fails a commit with.
          "${PROJECT_SOURCE_DIR}/src/render/backend/camera/camera_rays.cc"
          "${PROJECT_SOURCE_DIR}/src/device/memory/accel_update.cc"
          "${PROJECT_SOURCE_DIR}/src/contract/film/film_layout.cc"
          "${PROJECT_SOURCE_DIR}/src/device/memory/held_prims.cc"
          "${PROJECT_SOURCE_DIR}/src/contract/product/image.cc"
          "${PROJECT_SOURCE_DIR}/src/contract/product/image_tiles.cc"
          "${PROJECT_SOURCE_DIR}/src/render/backend/light/emitter.cc"
          "${PROJECT_SOURCE_DIR}/src/render/backend/material/base_color.cc"
          "${PROJECT_SOURCE_DIR}/src/render/backend/spectrum/blackbody.cc"
          "${PROJECT_SOURCE_DIR}/src/render/backend/spectrum/spectral_tables.cc"
  HEADERS base/colorimetry base/core base/diagnostic base/identity
          base/machine base/math base/quantity contract/film contract/metric
          contract/pass contract/prim contract/product device/gpu device/memory
          device/pipeline render/backend/camera render/backend/density
          render/backend/guiding render/backend/integrator render/backend/light
          render/backend/material render/backend/pixel render/backend/sampler
          render/backend/spectrum
  LINK umbra::base::bridge::cuda umbra::base::bridge::optix Imath::Imath
       OpenQMC::OpenQMC
       umbra_spectral_tables ${CMAKE_DL_LIBS})
set_target_properties(umbra_device_gpu_backend PROPERTIES
  OUTPUT_NAME umbra-gpu
  LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib")
# Needs a GPU to run: reported apart from the rest (UmbraCoverage.cmake).
umbra_add_coverage_object(umbra_device_gpu_backend GPU)

# The wavefront's programs, which run the single-source code:
# std::array's members are constexpr host functions, which device code calls
# under --expt-relaxed-constexpr.
umbra_add_optix_programs(umbra_device_gpu_backend SOURCES wavefront.cu
                         FUNCTION WavefrontPrograms
                         NAMESPACE umbra::device::gpu::backend)
target_link_libraries(umbra_device_gpu_backend_WavefrontPrograms_ptx PRIVATE
                      Imath::Imath OpenQMC::OpenQMC)
target_compile_options(umbra_device_gpu_backend_WavefrontPrograms_ptx PRIVATE
                       --expt-relaxed-constexpr -Werror=all-warnings)
