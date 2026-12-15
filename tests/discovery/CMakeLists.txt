# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_discovery_tests
  SOURCES
  browser_test.cc
  cluster_test.cc
  own_address_test.cc
  responder_test.cc
  DEPENDS
  discovery
  ext::mdns)
