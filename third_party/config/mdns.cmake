# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Initial cache for mjansson/mdns (cmake -C): the mDNS and DNS-SD library of
# one C header, mdns.h, and its mdns CMake package, which umbra's mDNS bridge
# finds, without its example program. The common settings of the layer come
# from layers/deps.cmake. The header throws nothing: it is C.

set(MDNS_BUILD_EXAMPLE OFF CACHE BOOL "")

# Its CMakeLists.txt asks for CMake 3.0, older than the 3.5 that CMake 4
# still accepts; its build uses nothing that changed since.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "")
