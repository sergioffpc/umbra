# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  movie
  SOURCES
  encode.cc
  encode_stats.cc
  hdr10.cc
  movie_plan.cc
  DEPENDS
  base::bridge::ffmpeg
  base::bridge::json
  base::bridge::ocio
  base::bridge::oiio
  base::core
  base::diagnostic
  base::math
  base::quantity)
