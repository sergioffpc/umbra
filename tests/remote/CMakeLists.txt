# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The tests of the change set wire format call its encoder and its decoder
# through the module's private header, src/remote/change_set_wire.h, as its
# fuzz target does.

umbra_add_test(
  umbra_remote_tests
  SOURCES
  blocks_test.cc
  change_set_wire_test.cc
  films_test.cc
  outbox_test.cc
  workers_test.cc
  frames_ahead_test.cc
  late_worker_test.cc
  protocol_test.cc
  render_node_frames_test.cc
  render_node_heartbeat_test.cc
  render_node_test.cc
  checkpoint_copies_test.cc
  returned_passes_test.cc
  DEPENDS
  remote
  device
  cluster
  render)
target_include_directories(umbra_remote_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/remote")
