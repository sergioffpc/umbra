# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The tests of the films' waits call them through the module's private header,
# src/network/service/film_waits.h, and those of the guidance through
# node_guidance.h. The render nodes and coordinator nodes that the tests run
# talk over the transport in memory of network/transport, and read the clock
# that a test moves by hand, of network/protocol.

umbra_add_test(
  umbra_network_service_tests
  SOURCES
  film_waits_test.cc
  node_guidance_test.cc
  outbox_test.cc
  render_node_frames_test.cc
  render_node_heartbeat_test.cc
  render_node_test.cc
  DEPENDS
  base::core
  base::identity
  base::math
  base::quantity
  contract::film
  contract::metric
  contract::pass
  contract::product
  contract::stage_identity
  network::protocol
  network::service
  network::transport)
target_link_libraries(umbra_network_service_tests PRIVATE
                      umbra_network_protocol_test_support
                      umbra_network_transport_test_support)
target_include_directories(umbra_network_service_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/network/service")
