# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(nlohmann_json 3 CONFIG REQUIRED)

umbra_add_bridge(
  json
  SOURCES
  json.cc
  DEPENDS
  base::core
  base::quantity
  LINK
  nlohmann_json::nlohmann_json)
