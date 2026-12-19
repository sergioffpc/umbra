# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(OSL 1.15 CONFIG REQUIRED)

umbra_add_bridge(
  osl
  SOURCES
  osl.cc
  DEPENDS
  base::core
  base::diagnostic
  LINK
  OSL::oslexec)
