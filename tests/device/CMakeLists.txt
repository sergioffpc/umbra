# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# FUZZTEST: the pixel filter's sampling and the camera's rays are checked as
# property tests too, over the domains of camera_domains.cc.
umbra_add_test(umbra_device_tests FUZZTEST SOURCES accel_update_test.cc base_color_test.cc camera_domains.cc camera_rays_test.cc change_set_check_test.cc change_set_test.cc cpu_copies_test.cc cpu_device_test.cc device_test.cc device_threads_test.cc embree_memory_test.cc film_test.cc id_fault_test.cc id_table_test.cc image_test.cc light_shapes_test.cc pixel_filter_test.cc DEPENDS device device::cpu ext::embree math)
target_link_libraries(umbra_device_tests PRIVATE umbra_core_test_support
                                                 umbra_math_test_support)

if(UMBRA_GPU_ENABLED)
  add_subdirectory(gpu)
endif()
