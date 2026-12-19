# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(mdns 1 CONFIG REQUIRED)

# mdns.h, a header of C. The package's target names no include directory
# (its install interface is empty), so the header is found next to the
# package, under the prefix's include/, and seen as a system header.
cmake_path(GET mdns_DIR PARENT_PATH umbra_mdns_share)
cmake_path(GET umbra_mdns_share PARENT_PATH umbra_mdns_share)
cmake_path(GET umbra_mdns_share PARENT_PATH umbra_mdns_prefix)
find_path(UMBRA_MDNS_INCLUDE_DIR mdns.h HINTS "${umbra_mdns_prefix}/include"
          NO_DEFAULT_PATH REQUIRED)

umbra_add_bridge(
  mdns
  SOURCES
  records.cc
  socket.cc
  DEPENDS
  base::core
  base::identity)
target_include_directories(umbra_base_bridge_mdns SYSTEM PRIVATE
                           "${UMBRA_MDNS_INCLUDE_DIR}")
