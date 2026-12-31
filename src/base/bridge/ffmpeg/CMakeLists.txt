# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# FFmpeg installs pkg-config files and no CMake package. pkg-config finds its
# three shared libraries and their headers. It searches PKG_CONFIG_PATH and
# the prefixes of CMAKE_PREFIX_PATH. The headers are C, and seen as system
# headers.
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFmpeg REQUIRED IMPORTED_TARGET libavformat libavcodec
                  libavutil)

umbra_add_bridge(
  ffmpeg
  SOURCES
  ffmpeg.cc
  movie.cc
  DEPENDS
  base::core
  base::diagnostic
  base::quantity
  LINK
  PkgConfig::FFmpeg)
