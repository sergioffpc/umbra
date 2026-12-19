# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_device_memory_tests
  SOURCES
  accel_update_test.cc
  frame_camera_test.cc
  id_table_test.cc
  DEPENDS
  base::quantity
  contract::prim
  contract::product
  device::memory
  device::pipeline
  render::backend::camera)
