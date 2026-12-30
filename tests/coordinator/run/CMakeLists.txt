# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# A coordinator node and a render node against each other in one process.
# The render node's stage is opened through the render delegate on a CPU
# device, beside a local render of the same stage through the session's
# test harness, tests/render/frontend/session/stage_render.h. The render
# nodes that the tests play run over the transport in memory, and send their
# films whole.

umbra_add_test(
  umbra_coordinator_run_tests
  SOURCES
  cancel_confirmation_test.cc
  checkpoints_test.cc
  cluster_map_test.cc
  coordinator_node_test.cc
  device_report_test.cc
  display_test.cc
  film_interval_test.cc
  frame_learning_test.cc
  frame_measures_test.cc
  frame_report_test.cc
  hang_watch_test.cc
  losses_test.cc
  pass_ledger_test.cc
  product_progress_test.cc
  products_test.cc
  render_phase_test.cc
  to_pass_test.cc
  zones_test.cc
  layer_registry.cc
  "${PROJECT_SOURCE_DIR}/tests/render/frontend/session/stage_render.cc"
  DEPENDS
  base::bridge::embree
  base::bridge::json
  base::bridge::openpgl
  base::bridge::ocio
  base::bridge::oiio
  base::bridge::usd
  base::colorimetry
  base::core
  base::diagnostic
  base::identity
  base::machine
  base::math
  base::quantity
  contract::film
  contract::metric
  contract::pass
  contract::prim
  contract::product
  contract::stage_digest
  contract::stage_identity
  coordinator::checkpoint
  coordinator::image
  coordinator::run
  device::cpu
  device::pipeline
  network::protocol
  network::service
  network::transport
  render::backend::guiding
  render::frontend::delegate
  render::frontend::session)
target_link_libraries(umbra_coordinator_run_tests PRIVATE
                      umbra_base_diagnostic_test_support
                      umbra_network_protocol_test_support
                      umbra_network_transport_test_support)
target_include_directories(
  umbra_coordinator_run_tests PRIVATE
  "${PROJECT_SOURCE_DIR}/tests/render/frontend/session"
  "${PROJECT_SOURCE_DIR}/src/coordinator/run")
# OpenUSD's Work, whose concurrency the harness limits under ThreadSanitizer,
# and Sdf, whose layer registry shows that the coordinator node closed its
# stage. The one source that reads it includes OpenUSD's headers, and so is
# built as a bridge is, with exceptions and RTTI.
find_package(pxr CONFIG REQUIRED)
target_link_libraries(umbra_coordinator_run_tests PRIVATE sdf work)
set_source_files_properties(layer_registry.cc PROPERTIES COMPILE_OPTIONS
                                                         "-fexceptions;-frtti")

# The file that includes OpenUSD, and through it oneTBB, keeps the default
# visibility in Release (see umbra_keep_default_visibility in
# cmake/UmbraModules.cmake).
umbra_keep_default_visibility(umbra_coordinator_run_tests layer_registry.cc)
