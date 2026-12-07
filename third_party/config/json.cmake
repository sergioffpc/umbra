# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Initial cache for nlohmann/json (cmake -C): the header-only JSON library
# and its nlohmann_json CMake package, which umbra's JSON bridge finds,
# without its tests. The common settings of the layer come from
# layers/deps.cmake. The headers throw on errors; the bridge, built with
# exceptions, catches them.

set(JSON_BuildTests OFF CACHE BOOL "")
set(JSON_Install ON CACHE BOOL "")
