# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  device/cpu
  SOURCES
  arena.cc
  bvh.cc
  commit.cc
  commit_log.cc
  copies.cc
  cpu_device.cc
  embree_memory.cc
  render.cc
  stages.cc
  trace.cc
  DEPENDS
  camera
  core
  device
  ext::embree
  film
  integrator
  light
  material
  math
  sampling
  spectrum)
