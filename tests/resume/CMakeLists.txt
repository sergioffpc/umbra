# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_resume_tests
  SOURCES
  checkpoint_file_test.cc
  resume_test.cc
  run_directory_test.cc
  DEPENDS
  resume
  ext::oiio)
