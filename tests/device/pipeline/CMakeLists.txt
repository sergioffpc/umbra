# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# The scene whose memory the devices estimate, which the tests of the CPU and
# GPU devices share (umbra_add_test_support).
umbra_add_test_support(
  device/pipeline
  SOURCES
  estimated_scene.cc
  DEPENDS
  base::core
  base::math
  base::quantity
  device::pipeline
  shared::metric
  shared::prim
  shared::product)
find_package(GTest CONFIG REQUIRED)
target_link_libraries(umbra_device_pipeline_test_support PUBLIC GTest::gtest)

umbra_add_test(
  umbra_device_pipeline_tests
  SOURCES
  device_choice_test.cc
  device_test.cc
  device_threads_test.cc
  frame_render_test.cc
  memory_check_test.cc
  memory_estimate_test.cc
  memory_tree_test.cc
  DEPENDS
  base::core
  base::identity
  base::machine
  base::quantity
  device::cpu
  device::pipeline
  render::backend::guiding
  shared::film
  shared::metric
  shared::pass
  shared::prim
  shared::product)
target_link_libraries(umbra_device_pipeline_tests PRIVATE
                      umbra_base_diagnostic_test_support
                      umbra_device_pipeline_test_support)
