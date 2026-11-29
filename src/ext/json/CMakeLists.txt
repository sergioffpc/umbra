# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(nlohmann_json 3 CONFIG REQUIRED)

umbra_add_ext_module(json SOURCES json.cc DEPENDS core
                     LINK nlohmann_json::nlohmann_json)
