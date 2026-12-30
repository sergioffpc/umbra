# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_shared_stage_identity_tests
  SOURCES
  stage_identity_test.cc
  DEPENDS
  shared::stage_identity)
