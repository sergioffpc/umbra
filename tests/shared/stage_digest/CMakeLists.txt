# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_shared_stage_digest_tests
  SOURCES
  stage_digest_test.cc
  DEPENDS
  base::core
  shared::stage_digest
  shared::stage_identity)
