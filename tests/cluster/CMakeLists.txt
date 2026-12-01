# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_cluster_tests
  SOURCES
  in_memory_transport_test.cc
  tcp_transport_test.cc
  DEPENDS
  cluster)
