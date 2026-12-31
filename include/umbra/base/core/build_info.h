// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the running binary was compiled: the build type, the kind of processor
// it is for, and the compiler. `umbra version` shows them, and a bug report
// quotes them. The same sources give a different program when any of the three
// changes. A Debug build, for example, renders many times slower than a
// Release one.
//
// cmake/GenerateBuildInfo.cmake writes the values into a copy of
// src/base/core/build_info.cc.in each time umbra is built. The commit is not
// here. It is in the Build (include/umbra/base/core/build.h), which the same
// file gives.

#pragma once

#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::core {

// How this binary was built. The strings have static storage
// duration.
struct BuildInfo {
  // The CMake build type, e.g. "Release".
  std::string_view build_type;
  // The target architecture, UMBRA_ARCH in cmake/UmbraCompiler.cmake. By
  // default it is "x86-64-v3" on amd64, and "armv8.2-a+fp16+dotprod+rcpc"
  // on arm64.
  std::string_view arch;
  // The compiler name and version, e.g. "clang X.Y.Z".
  std::string_view compiler;
};

// Returns how this binary was built. The call is cheap, and the result is
// the same for the whole run.
BuildInfo GetBuildInfo();

}  // namespace umbra::base::core

UMBRA_ASSUME_NONNULL_END
