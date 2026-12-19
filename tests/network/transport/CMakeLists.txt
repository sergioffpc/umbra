# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The transport in memory, in_memory_transport.h, is a test double. The
# tests of network/transport, network/service and coordinator/run, and the
# connection benchmark, run their coordinator nodes and render nodes over it.
# No production target links it (umbra_add_test_support). It runs both ends'
# steps of the handshake and of the token's exchange, which are private
# headers of the module, and the tests run the token's steps by hand.

umbra_add_test_support(
  network/transport
  SOURCES
  in_memory_transport.cc
  DEPENDS
  base::core
  base::identity
  network::transport)
target_include_directories(umbra_network_transport_test_support PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/network/transport")

umbra_add_test(
  umbra_network_transport_tests
  SOURCES
  handshake_test.cc
  in_memory_transport_test.cc
  tcp_transport_test.cc
  token_test.cc
  DEPENDS
  base::core
  base::identity
  base::quantity
  network::transport)
target_link_libraries(umbra_network_transport_tests PRIVATE
                      umbra_base_diagnostic_test_support
                      umbra_network_transport_test_support)
target_include_directories(umbra_network_transport_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/network/transport")
