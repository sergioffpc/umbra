# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Imath, which this module still names directly until the migration to
# umbra::math reaches it
# (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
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
