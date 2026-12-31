# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# A film sent whole, send_film.h, which the tests of network/service and
# coordinator/run send as a render node would, and the clock that a test moves
# by hand, manual_clock.h. No production target links it
# (umbra_add_test_support).

umbra_add_test_support(
  network/protocol
  SOURCES
  send_film.cc
  DEPENDS
  base::core
  network::protocol
  network::transport
  shared::film)

umbra_add_test(
  umbra_network_protocol_tests
  SOURCES
  chunks_test.cc
  liveness_test.cc
  protocol_test.cc
  DEPENDS
  base::core
  base::identity
  base::machine
  base::math
  base::quantity
  network::protocol
  network::transport
  shared::film
  shared::metric
  shared::pass
  shared::product)
target_link_libraries(umbra_network_protocol_tests PRIVATE
                      umbra_network_protocol_test_support
                      umbra_network_transport_test_support)
