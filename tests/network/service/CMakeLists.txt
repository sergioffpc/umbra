# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The tests of the outbox call it through the module's private header,
# src/network/service/outbox.h. The render nodes and coordinator nodes that
# the tests run talk over the transport in memory of network/transport.

umbra_add_test(
  umbra_network_service_tests
  SOURCES
  outbox_test.cc
  render_node_frames_test.cc
  render_node_heartbeat_test.cc
  render_node_test.cc
  DEPENDS
  base::core
  base::identity
  base::quantity
  contract::film
  contract::metric
  contract::pass
  contract::product
  contract::provenance
  network::protocol
  network::service
  network::transport)
target_link_libraries(umbra_network_service_tests PRIVATE
                      umbra_network_transport_test_support)
target_include_directories(umbra_network_service_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/network/service")
