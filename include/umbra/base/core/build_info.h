// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the running binary was built: the build type, target architecture
// and compiler. `umbra version` shows it, and a bug report quotes it.
// cmake/GenerateBuildInfo.cmake writes the values into a copy of
// src/base/core/build_info.cc.in on every build. The commit of the binary is
// in its Build (include/umbra/base/core/build.h), which the same file gives.

#pragma once

#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::core {

// Says how this binary was built. The strings have static storage
// duration.
struct BuildInfo {
  // The CMake build type, e.g. "Release".
  std::string_view build_type;
  // The target architecture, UMBRA_ARCH in cmake/UmbraCompiler.cmake. By
  // default it is "x86-64-v3" on amd64, and "armv8.2-a+fp16+dotprod+rcpc"
  // on arm64.
  std::string_view arch;
  // The compiler name and version, e.g. "clang 23.1.7".
  std::string_view compiler;
};

// Returns how this binary was built. The call is cheap, and the result is
// the same for the whole run.
BuildInfo GetBuildInfo();

}  // namespace umbra::base::core

UMBRA_ASSUME_NONNULL_END
