# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(OpenColorIO 2 CONFIG REQUIRED)

umbra_add_bridge(
  ocio
  SOURCES
  ocio.cc
  DEPENDS
  base::core
  base::diagnostic
  LINK
  OpenColorIO::OpenColorIO)
