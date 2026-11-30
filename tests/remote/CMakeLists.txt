# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_remote_tests
  SOURCES
  blocks_test.cc
  films_test.cc
  workers_test.cc
  late_worker_test.cc
  returned_passes_test.cc
  DEPENDS
  remote
  device
  cluster)
