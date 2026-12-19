# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# A coordinator node and a render node against each other in one process, the
# render node's stage opened through the render delegate on a CPU device,
# beside a local render of the same stage through the delegate's test
# harness, tests/delegate/stage_render.h.

umbra_add_test(
  umbra_coordinator_tests
  SOURCES
  blocks_test.cc
  cancel_confirmation_test.cc
  cluster_map_test.cc
  checkpoints_test.cc
  coordinator_node_test.cc
  display_test.cc
  film_interval_test.cc
  frame_measures_test.cc
  frame_report_test.cc
  losses_test.cc
  pass_ledger_test.cc
  product_film_test.cc
  product_progress_test.cc
  layer_registry.cc
  "${PROJECT_SOURCE_DIR}/tests/delegate/stage_render.cc"
  DEPENDS
  cluster
  coordinator
  delegate
  device
  device::cpu
  ext::embree
  ext::json
  ext::ocio
  ext::oiio
  ext::usd
  remote
  render
  resume)
# The render nodes the tests play run over cluster's transport in memory,
# and send their films whole.
target_link_libraries(umbra_coordinator_tests PRIVATE
                      umbra_cluster_test_support umbra_core_test_support
                      umbra_remote_test_support)
# OpenUSD's Work, whose concurrency the harness limits under ThreadSanitizer,
# and Sdf, whose layer registry shows the coordinator node closed its stage: the
# one source that reads it includes OpenUSD's headers, and so is built as
# the bridge is, with exceptions and RTTI.
find_package(pxr CONFIG REQUIRED)
target_link_libraries(umbra_coordinator_tests PRIVATE sdf work)
set_source_files_properties(layer_registry.cc PROPERTIES COMPILE_OPTIONS
                                                         "-fexceptions;-frtti")
target_include_directories(umbra_coordinator_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/tests/delegate")
