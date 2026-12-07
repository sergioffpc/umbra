// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the running binary was built: the commit, build type, target
// architecture and compiler, which `umbra version` shows and a bug report
// quotes. The values are written into src/core/build_info.cc.in on every
// build.

#ifndef UMBRA_CORE_BUILD_INFO_H_
#define UMBRA_CORE_BUILD_INFO_H_

#include <string_view>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// How this binary was built. The strings have static storage duration.
struct BuildInfo {
  // Full hash of the commit built, followed by "-dirty" when tracked files
  // had uncommitted changes; "unknown" when built outside a git checkout.
  std::string_view commit;
  // The CMake build type, e.g. "Release".
  std::string_view build_type;
  // The target architecture: "x86-64-v3" on amd64, "apple-m2" on arm64
  // (UMBRA_ARCH in cmake/UmbraCompiler.cmake).
  std::string_view arch;
  // The compiler name and version, e.g. "clang 23.1.6".
  std::string_view compiler;
};

// Returns how this binary was built; cheap, and the same for the whole run.
// See BuildInfo.
BuildInfo GetBuildInfo();

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_BUILD_INFO_H_
