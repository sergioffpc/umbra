# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Imath, the math framework, called directly by every module
# (docs/adr/0019-imath-is-the-math-framework.md).
find_package(Imath 3.2 CONFIG REQUIRED)

umbra_add_module(
  movie
  SOURCES
  encode.cc
  hdr10.cc
  DEPENDS
  core
  ext::ffmpeg
  ext::ocio
  ext::oiio
  LINK
  Imath::Imath)
