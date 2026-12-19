# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The tests of the outbox call it through the module's private header,
# src/remote/outbox.h. The render nodes and coordinator nodes the tests run talk
# over cluster's transport in memory.

# A film sent whole, send_film.h, which the tests of remote and coordinator
# send as a render node would; no production target links it
# (umbra_add_test_support).
umbra_add_test_support(
  remote
  SOURCES
  send_film.cc
  DEPENDS
  cluster
  device
  remote)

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
target_link_libraries(umbra_remote_tests PRIVATE umbra_cluster_test_support
                                                 umbra_remote_test_support)
