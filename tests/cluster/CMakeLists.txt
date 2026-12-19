# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The transport in memory, in_memory_transport.h, is a test double: the
# tests of cluster, coordinator and remote and the connection benchmark run
# their coordinator nodes and render nodes over it, and no production target
# links it (umbra_add_test_support).

umbra_add_test_support(
  cluster
  SOURCES
  in_memory_transport.cc
  DEPENDS
  cluster)
# Both ends' steps of the handshake and the token's exchange, which it runs
# in turn: src/cluster/handshake.h and src/cluster/authentication.h.
target_include_directories(umbra_cluster_test_support PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/cluster")

umbra_add_test(
  umbra_cluster_tests
  SOURCES
  in_memory_transport_test.cc
  tcp_transport_test.cc
  token_test.cc
  DEPENDS
  cluster)
target_link_libraries(umbra_cluster_tests PRIVATE umbra_cluster_test_support
                      umbra_core_test_support)
# The steps of the token's exchange, src/cluster/authentication.h, which the
# tests run by hand.
target_include_directories(umbra_cluster_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/cluster")
