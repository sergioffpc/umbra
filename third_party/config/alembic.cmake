# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Initial cache for Alembic (cmake -C): libAlembic, which reads and writes
# Ogawa archives, the only kind OpenUSD's usdAbc file format plugin needs
# here, without HDF5, Python bindings, the abc* command line tools, examples
# or tests. The common settings of the layer come from layers/deps.cmake.
#
# Ogawa has been Alembic's default archive format since Alembic 1.5; HDF5
# archives are legacy, and leaving HDF5 out keeps a C library and its global
# lock out of usdAbc (config/OpenUSD.cmake turns its HDF5 support off too).
# Alembic reports errors by throwing, so umbra code that calls it directly
# would belong in src/ext/; umbra reads Alembic only through usdAbc.

set(USE_HDF5 OFF CACHE BOOL "")
set(USE_PYALEMBIC OFF CACHE BOOL "")
set(USE_BINARIES OFF CACHE BOOL "")
set(USE_EXAMPLES OFF CACHE BOOL "")
set(USE_TESTS OFF CACHE BOOL "")
set(USE_ARNOLD OFF CACHE BOOL "")
set(USE_MAYA OFF CACHE BOOL "")
set(USE_PRMAN OFF CACHE BOOL "")
set(BUILD_TESTING OFF CACHE BOOL "")
set(ALEMBIC_BUILD_LIBS ON CACHE BOOL "")
set(ALEMBIC_SHARED_LIBS ON CACHE BOOL "")

# Alembic falls back to C++14 when it is given no standard; umbra's own is
# C++23, as for Abseil.
set(CMAKE_CXX_STANDARD 23 CACHE STRING "")
set(CMAKE_CXX_STANDARD_REQUIRED ON CACHE BOOL "")
