// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra version` shows the version and the build. See
// apps/umbra/commands/version.h.

#include "commands/version.h"

#include <print>
#include <string>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/core/build_info.h"
#include "umbra/core/version.h"

namespace umbra::commands {

void PrintVersion(const cli::ParsedCommand& version) {
  std::println("umbra version {}", core::Version());
  if (version.Count("build-options") == 0) {
    return;
  }
  const core::BuildInfo build = core::GetBuildInfo();
  std::println("cpu: {}", build.arch);
  const std::string commit = ShortCommit(build.commit);
  if (commit.empty()) {
    std::println("no commit associated with this build");
  } else {
    std::println("built from commit: {}", commit);
  }
  std::println("build type: {}", build.build_type);
  std::println("compiler: {}", build.compiler);
}

}  // namespace umbra::commands
