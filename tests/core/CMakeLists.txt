# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# The sinks the tests of every module capture what the libraries log and
# report with, since core writes nothing without one.
umbra_add_test_support(core SOURCES diagnostics_capture.cc DEPENDS core)

# FUZZTEST: the wrapping multiply is checked as a property test.
umbra_add_test(umbra_core_tests FUZZTEST SOURCES apportion_test.cc
               cpu_topology_test.cc file_system_test.cc
               lazy_format_test.cc live_devices_test.cc log_test.cc
               machine_sample_test.cc network_mounts_test.cc node_figures_test.cc
               progress_test.cc
               fraction_test.cc index_test.cc quantity_format_test.cc
               quantity_test.cc
               safety_test.cc version_test.cc wrapping_test.cc
               DEPENDS core)
target_link_libraries(umbra_core_tests PRIVATE umbra_core_test_support)
target_compile_definitions(umbra_core_tests PRIVATE
                           UMBRA_EXPECTED_VERSION="${PROJECT_VERSION}")
