# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The light record of the GPU's programs, the GPU's NVML figures and the pixels
# of a zone are made by host code that needs no GPU. Their tests build those
# sources themselves, so they run where the GPU module is not built. The steps
# that the loader asks of a GPU are tested against a fake GPU.

umbra_add_test(
  umbra_device_gpu_tests
  SOURCES
  light_record_test.cc
  nvml_test.cc
  paths_test.cc
  zone_pixels_test.cc
  zone_steps_test.cc
  "${PROJECT_SOURCE_DIR}/src/device/gpu/backend/light_record.cc"
  "${PROJECT_SOURCE_DIR}/src/device/gpu/backend/nvml.cc"
  "${PROJECT_SOURCE_DIR}/src/device/gpu/backend/rows.cc"
  "${PROJECT_SOURCE_DIR}/src/device/gpu/backend/zone_pixels.cc"
  DEPENDS
  base::colorimetry
  base::core
  base::machine
  base::math
  base::quantity
  contract::film
  contract::pass
  contract::prim
  contract::product
  device::gpu
  render::backend::integrator
  render::backend::light
  render::backend::sampler
  render::backend::spectrum)
target_include_directories(
  umbra_device_gpu_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/device/gpu"
  "${PROJECT_SOURCE_DIR}/src/device/gpu/backend")

# The GPU's render and its id faults against the CPU's, and its estimate of a
# frame's memory, through the GPU module of the build tree: they need a GPU. The renders are compared by the
# integrator's test of two device films. The guided renders take a field that
# Open PGL trains, through its bridge.
if(UMBRA_GPU_ENABLED)
  find_package(openpgl 0.7.1 CONFIG REQUIRED)
  umbra_add_test(
    umbra_device_gpu_module_tests
    SOURCES
    estimate_test.cc
    id_fault_test.cc
    module_test.cc
    DEPENDS
    base::bridge::embree
    base::bridge::openpgl
    base::colorimetry
    base::core
    base::identity
    base::math
    base::quantity
    contract::film
    contract::metric
    contract::pass
    contract::prim
    contract::product
    device::cpu
    device::gpu
    device::pipeline
    render::backend::camera
    render::backend::guiding
    render::backend::integrator
    render::backend::pixel
    render::backend::sampler
    render::backend::spectrum
    LABELS
    gpu)
  target_link_libraries(umbra_device_gpu_module_tests PRIVATE
                        umbra_device_pipeline_test_support
                        umbra_render_backend_integrator_test_support)
  target_compile_definitions(
    umbra_device_gpu_module_tests PRIVATE
    UMBRA_GPU_MODULE_PATH="$<TARGET_FILE:umbra_device_gpu_backend>")
  add_dependencies(umbra_device_gpu_module_tests umbra_device_gpu_backend)
endif()
