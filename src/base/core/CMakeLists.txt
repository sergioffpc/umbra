# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  base/core
  SOURCES
  build.cc
  error.cc
  version.cc)

set_source_files_properties(version.cc PROPERTIES
  COMPILE_DEFINITIONS UMBRA_PROJECT_VERSION="${PROJECT_VERSION}")

umbra_add_build_info(umbra_base_core TEMPLATE build_info.cc.in)
