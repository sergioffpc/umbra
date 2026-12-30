# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_device_pipeline_tests
  SOURCES
  device_choice_test.cc
  device_test.cc
  device_threads_test.cc
  frame_render_test.cc
  memory_estimate_test.cc
  DEPENDS
  base::core
  base::identity
  base::machine
  base::quantity
  contract::film
  contract::metric
  contract::pass
  contract::prim
  contract::product
  device::cpu
  device::pipeline
  render::backend::guiding)
target_link_libraries(umbra_device_pipeline_tests PRIVATE
                      umbra_base_diagnostic_test_support)
