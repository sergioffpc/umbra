# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(OpenImageDenoise 2 CONFIG REQUIRED)

umbra_add_bridge(
  oidn
  SOURCES
  oidn.cc
  owners.cc
  DEPENDS
  base::core
  base::diagnostic
  base::identity
  base::machine
  base::quantity
  LINK
  OpenImageDenoise)
