# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The change sets with faults come from the validation's tests,
# tests/device/validation/faulty_change_sets.h. The noise of a color seen at
# four wavelengths comes from the integrator's test support. The guiding fields
# that the path tracer's tests hand the device are trained by Open PGL, through
# its bridge, on samples of their own or on those of the guiding field's test
# support.

find_package(openpgl 0.7.1 CONFIG REQUIRED)

umbra_add_test(
  umbra_device_cpu_tests
  SOURCES
  cpu_copies_test.cc
  cpu_device_test.cc
  cpu_estimate_test.cc
  cpu_path_tracer_test.cc
  embree_memory_test.cc
  id_fault_test.cc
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
  device::pipeline
  render::backend::guiding
  render::backend::material
  render::backend::spectrum)
target_link_libraries(umbra_device_cpu_tests PRIVATE
                      umbra_device_pipeline_test_support
                      umbra_render_backend_guiding_test_support
                      umbra_render_backend_integrator_test_support)
# The tests refuse Embree's allocations through the device's memory monitor
# (src/device/cpu/embree_memory.h), to run a device out of memory.
target_include_directories(umbra_device_cpu_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/device/cpu")

# The tests that include oneTBB keep the default visibility in Release (see
# umbra_keep_default_visibility in cmake/UmbraModules.cmake).
umbra_keep_default_visibility(
  umbra_device_cpu_tests
  cpu_path_tracer_test.cc
  embree_memory_test.cc)
