# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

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
  math)
