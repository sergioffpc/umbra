// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra version` shows the version and the build. See
// apps/umbra/commands/version.h.

#include "commands/version.h"

#include <print>

#include "command_line.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/build_info.h"
#include "umbra/base/core/version.h"

namespace umbra::commands {

void PrintVersion(const cli::ParsedCommand& version) {
  std::println("umbra version {}", base::core::Version());
  if (version.Count("build-options") == 0) {
    return;
  }
  const base::core::BuildInfo build = base::core::GetBuildInfo();
  std::println("cpu: {}", build.arch);
  const base::core::Build abbreviated =
      base::core::Abbreviated(base::core::ThisBuild());
  if (abbreviated.commit.empty()) {
    std::println("no commit associated with this build");
  } else {
    std::println("built from commit: {}", abbreviated.commit);
  }
  std::println("build type: {}", build.build_type);
  std::println("compiler: {}", build.compiler);
}

}  // namespace umbra::commands
