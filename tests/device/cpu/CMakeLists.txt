# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The change sets with faults come from the validation's tests,
# tests/device/validation/faulty_change_sets.h. The noise of a color seen at
# four wavelengths comes from the integrator's test support.

umbra_add_test(
  umbra_device_cpu_tests
  SOURCES
  cpu_copies_test.cc
  cpu_device_test.cc
  cpu_path_tracer_test.cc
  embree_memory_test.cc
  id_fault_test.cc
  DEPENDS
  base::bridge::embree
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
  render::backend::material
  render::backend::spectrum)
target_link_libraries(umbra_device_cpu_tests PRIVATE
                      umbra_render_backend_integrator_test_support)
