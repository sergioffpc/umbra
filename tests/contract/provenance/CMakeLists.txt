# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_contract_provenance_tests
  SOURCES
  stage_identity_test.cc
  DEPENDS
  base::core
  contract::provenance)
