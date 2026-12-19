# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# The light record of the GPU's programs, and the GPU's NVML figures, are made
# by host code that needs no GPU: their tests build those sources themselves,
# so that they run where the GPU module is not built.
umbra_add_test(
  umbra_device_tests
  SOURCES
  accel_update_test.cc
  batch_size_test.cc
  change_set_check_test.cc
  change_set_test.cc
  colorimetry_test.cc
  cpu_copies_test.cc
  cpu_device_test.cc
  cpu_path_tracer_test.cc
  device_kind_test.cc
  device_test.cc
  device_threads_test.cc
  embree_memory_test.cc
  film_layout_test.cc
  gpu/light_record_test.cc
  gpu/nvml_test.cc
  id_fault_test.cc
  id_table_test.cc
  image_test.cc
  "${PROJECT_SOURCE_DIR}/src/device/gpu/backend/light_record.cc"
  "${PROJECT_SOURCE_DIR}/src/device/gpu/backend/nvml.cc"
  "${PROJECT_SOURCE_DIR}/src/device/gpu/backend/rows.cc"
  DEPENDS
  device
  device::cpu
  ext::embree
  material
  math
  spectrum)
target_include_directories(umbra_device_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/device/gpu/backend")
# The noise of a color seen at four wavelengths comes from the integrator's test
# support.
target_link_libraries(umbra_device_tests PRIVATE umbra_core_test_support
                                                umbra_integrator_test_support)

if(UMBRA_GPU_ENABLED)
  add_subdirectory(gpu)
endif()
