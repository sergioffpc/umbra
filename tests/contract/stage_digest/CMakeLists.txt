# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_contract_stage_digest_tests
  SOURCES
  stage_digest_test.cc
  DEPENDS
  base::core
  contract::stage_digest
  contract::stage_identity)
