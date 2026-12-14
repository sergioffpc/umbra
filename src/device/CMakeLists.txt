# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Imath, which this module still names directly until the migration to
# umbra::math reaches it
# (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
find_package(Imath 3.2 CONFIG REQUIRED)

umbra_add_module(
  device
  SOURCES
  accel_update.cc
  change_set_check.cc
  check_prototype.cc
  check_replaced_prims.cc
  check_state.cc
  device.cc
  device_threads.cc
  film_layout.cc
  held_prims.cc
  host_film.cc
  image.cc
  pass_counter.cc
  pass_ranges.cc
  product_passes.cc
  DEPENDS
  core
  math
  LINK
  Imath::Imath)

