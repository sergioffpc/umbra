# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_cluster_tests
  SOURCES
  in_memory_transport_test.cc
  tcp_transport_test.cc
  token_test.cc
  DEPENDS
  cluster)
# The steps of the token's exchange, src/cluster/authentication.h, which the
# tests run by hand.
target_include_directories(umbra_cluster_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/cluster")
