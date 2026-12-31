# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The configure step of FFmpeg, which layers/deps.cmake runs in FFmpeg's
# build tree (cmake -P): FFmpeg has its own configure script, not a CMake
# project, so its options are the script's flags rather than an initial
# cache. The release ships this file with FFmpeg's source, as the scripts
# that control its compilation (cmake/InstallRuntime.cmake).
#
# FFmpeg is LGPL-2.1-or-later, and stays so: the build passes neither
# --enable-gpl nor --enable-nonfree (nor --enable-version3), and the step
# fails unless configure reports that license. It builds shared libraries
# only, so that a user can replace them, as the LGPL requires
# (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md): libavutil,
# libavcodec with libaom's AV1 encoder alone, and libavformat with the MP4
# muxer and the file protocol alone. No documentation, network, hardware
# acceleration, device or filter library, scaler or resampler, and no
# library configure would detect on the system by itself.
#
# Its one program is ffprobe, a tool of the deps image that reads the movies
# umbra encode writes: their streams, container and color metadata. The MOV
# demuxer and the AV1 parser are what it reads with, and decode no frame.
# ffprobe finds the libraries in /opt/umbra/lib, and no release image
# carries it (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md).
#
# Like every library of the layer, it is a Release build without debug
# symbols for umbra's target CPU, x86-64-v3 on amd64 and
# armv8.2-a+fp16+dotprod+rcpc on arm64 (FFmpeg picks its SIMD at run time),
# with RUNPATH $ORIGIN, so that libavformat finds libavcodec and libavcodec
# finds libaom next to it. Its x86 assembly is nasm's, an Ubuntu package of the build stage of
# docker/deps.Dockerfile; its arm64 assembly is the compiler's. pkg-config,
# which the toolchain image carries, finds libaom, through the aom.pc that
# libaom installs in the layer's prefix and nowhere else.
#
# Run as:
#   cmake -DSOURCE_DIR=<FFmpeg> -DPREFIX=<prefix> [-DSTAGING_DIR=<dir>] \
#         -DC_COMPILER=<cc> -DAR=<ar> -DRANLIB=<ranlib> -DNM=<nm> \
#         -DARCH_FLAG=<-march=...> -P FFmpeg.cmake

cmake_minimum_required(VERSION 4.2)

foreach(variable IN ITEMS SOURCE_DIR PREFIX C_COMPILER AR RANLIB NM ARCH_FLAG)
  if(NOT ${variable})
    message(FATAL_ERROR "FFmpeg.cmake: ${variable} is not set")
  endif()
endforeach()

# The layer's prefix, where libaom is, under the staging directory when
# there is one: pkgconf then puts the staging directory in front of the
# paths aom.pc gives.
set(ENV{PKG_CONFIG_LIBDIR} "${STAGING_DIR}${PREFIX}/lib/pkgconfig")
set(ENV{PKG_CONFIG_PATH} "")
if(STAGING_DIR)
  set(ENV{PKG_CONFIG_SYSROOT_DIR} "${STAGING_DIR}")
endif()

set(arguments
  "--prefix=${PREFIX}"
  "--libdir=${PREFIX}/lib"
  "--shlibdir=${PREFIX}/lib"
  "--cc=${C_COMPILER}"
  "--ar=${AR}"
  "--ranlib=${RANLIB}"
  "--nm=${NM}"
  "--extra-cflags=${ARCH_FLAG}"
  # $ORIGIN, escaped for configure, which unescapes the flag once, for make,
  # which expands the link rule twice, and for the shell that runs it.
  [=[--extra-ldsoflags=-Wl,--enable-new-dtags -Wl,-rpath,\\\$\$\$\$ORIGIN]=]
  # ffprobe's RUNPATH: the libraries' directory under the prefix, where the
  # image installs them.
  "--extra-ldexeflags=-Wl,--enable-new-dtags -Wl,-rpath,${PREFIX}/lib"
  --enable-shared
  --disable-static
  --disable-debug
  --disable-stripping
  --disable-programs
  --enable-ffprobe
  --disable-doc
  --disable-autodetect
  --disable-iconv
  --disable-network
  --disable-avdevice
  --disable-avfilter
  --disable-swresample
  --disable-swscale
  --disable-everything
  --enable-libaom
  --enable-encoder=libaom_av1
  --enable-muxer=mp4
  --enable-demuxer=mov
  --enable-parser=av1
  --enable-protocol=file)

execute_process(COMMAND "${SOURCE_DIR}/configure" ${arguments}
                COMMAND_ERROR_IS_FATAL ANY)

# The license configure settled on, from the flags above.
file(STRINGS config.h license REGEX "^#define FFMPEG_LICENSE ")
if(NOT license STREQUAL "#define FFMPEG_LICENSE \"LGPL version 2.1 or later\"")
  message(FATAL_ERROR "FFmpeg.cmake: FFmpeg is configured as ${license}, "
                      "not LGPL version 2.1 or later")
endif()
