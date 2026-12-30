# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_movie_tests
  SOURCES
  encode_stats_test.cc
  encode_test.cc
  hdr10_test.cc
  movie_plan_test.cc
  DEPENDS
  base::bridge::ffmpeg
  base::bridge::json
  base::bridge::ocio
  base::bridge::oiio
  base::core
  base::quantity
  movie)
