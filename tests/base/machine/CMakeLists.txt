# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_base_machine_tests
  SOURCES
  cpu_affinity_test.cc
  cpu_topology_test.cc
  file_system_test.cc
  io_wait_test.cc
  live_devices_test.cc
  live_waits_test.cc
  machine_sample_test.cc
  network_mounts_test.cc
  node_figures_test.cc
  thread_wait_test.cc
  wait_sampler_test.cc
  DEPENDS
  base::core
  base::identity
  base::machine
  base::quantity)
