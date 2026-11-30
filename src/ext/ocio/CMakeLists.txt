# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(Imath 3 CONFIG REQUIRED)
find_package(OpenColorIO 2 CONFIG REQUIRED)

umbra_add_ext_module(ocio SOURCES ocio.cc DEPENDS core
                     LINK Imath::Imath OpenColorIO::OpenColorIO)
