# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The FFmpeg bridge's tests: movies written, and read back as bytes.

umbra_add_test(
  umbra_base_bridge_ffmpeg_tests
  SOURCES
  movie_test.cc
  DEPENDS
  base::bridge::ffmpeg
  base::quantity)
