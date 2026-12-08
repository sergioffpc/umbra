# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The tests of the outbox call it through the module's private header,
# src/remote/outbox.h. The render nodes and coordinators the tests run talk
# over cluster's transport in memory.

umbra_add_test(
  umbra_remote_tests
  SOURCES
  blocks_test.cc
  outbox_test.cc
  protocol_test.cc
  render_node_frames_test.cc
  render_node_heartbeat_test.cc
  render_node_test.cc
  DEPENDS
  remote
  device
  cluster
  render)
target_include_directories(umbra_remote_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/remote")
target_link_libraries(umbra_remote_tests PRIVATE umbra_cluster_test_support)
