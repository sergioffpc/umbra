# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  resume
  SOURCES
  checkpoint_file.cc
  resume.cc
  run_directory.cc
  DEPENDS
  core
  delegate
  device
  ext::oiio)
