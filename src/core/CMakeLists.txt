# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(core
  SOURCES
    apportion.cc
    cgroup.cc
    cpu_topology.cc
    error.cc
    file_system.cc
    floating_point.cc
    io_wait.cc
    live_devices.cc
    machine_sample.cc
    node_figures.cc
    log.cc
    memory_policy.cc
    network_mounts.cc
    number_format.cc
    progress.cc
    quantity_format.cc
    signal_stack.cc
    system_figures.cc
    thread_setup.cc
    version.cc)

# Only version.cc sees the version, so a version bump recompiles one file.
set_source_files_properties(version.cc PROPERTIES
  COMPILE_DEFINITIONS UMBRA_PROJECT_VERSION="${PROJECT_VERSION}")

umbra_add_build_info(umbra_core TEMPLATE build_info.cc.in)
