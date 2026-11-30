# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(Imath 3 CONFIG REQUIRED)

# FFmpeg installs pkg-config files and no CMake package: its headers and its
# three shared libraries are found in the prefixes. They are C, and seen as
# system headers.
find_path(UMBRA_FFMPEG_INCLUDE_DIR libavcodec/avcodec.h REQUIRED)
set(umbra_ffmpeg_libraries)
foreach(library IN ITEMS avformat avcodec avutil)
  find_library(UMBRA_FFMPEG_${library}_LIBRARY ${library} REQUIRED)
  list(APPEND umbra_ffmpeg_libraries "${UMBRA_FFMPEG_${library}_LIBRARY}")
endforeach()

umbra_add_ext_module(ffmpeg SOURCES ffmpeg.cc movie.cc DEPENDS core
                     LINK Imath::Imath ${umbra_ffmpeg_libraries})
target_include_directories(umbra_ext_ffmpeg SYSTEM PRIVATE
                           "${UMBRA_FFMPEG_INCLUDE_DIR}")
