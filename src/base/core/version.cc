// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The version of umbra, taken from the CMake project at compile time.
//
// 1. Return UMBRA_PROJECT_VERSION, a string literal the build defines.

#include "umbra/base/core/version.h"

#include <string_view>

namespace umbra::base::core {

// UMBRA_PROJECT_VERSION is the version of the CMake project.
// src/base/core/CMakeLists.txt defines it.
std::string_view Version() { return UMBRA_PROJECT_VERSION; }

}  // namespace umbra::base::core
