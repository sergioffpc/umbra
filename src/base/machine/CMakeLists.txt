# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  base/machine
  SOURCES
  cgroup.cc
  cpu_affinity.cc
  cpu_topology.cc
  file_system.cc
  io_wait.cc
  live_devices.cc
  live_waits.cc
  machine_sample.cc
  memory_policy.cc
  network_mounts.cc
  node_figures.cc
  system_figures.cc
  thread_wait.cc
  wait_sampler.cc
  DEPENDS
  base::core
  base::diagnostic
  base::identity
  base::quantity
  base::thread)
