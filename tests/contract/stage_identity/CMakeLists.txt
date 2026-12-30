# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_contract_stage_identity_tests
  SOURCES
  stage_identity_test.cc
  DEPENDS
  contract::stage_identity)
