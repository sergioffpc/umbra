// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a build is abbreviated and written, declared in
// include/umbra/base/core/build.h. ThisBuild is apart, in the file that
// every build generates (src/base/core/build_info.cc.in). So the fuzz
// targets compile this file without a generated one (fuzz/CMakeLists.txt).
//
// A commit is abbreviated in three steps:
// 1. An unknown commit, "unknown" or empty, becomes empty.
// 2. The mark "-dirty" is set aside, if the commit ends in it.
// 3. The hash is cut to its first 12 digits, and the mark follows it again.
//
// Setting the mark aside first keeps a short hash whole: "8bf805a-dirty"
// stays as it is.

#include "umbra/base/core/build.h"

#include <cstddef>
#include <format>
#include <string>
#include <string_view>

namespace umbra::base::core {
namespace {

// The digits of an abbreviated hash. Twelve tell the commits of a large
// repository apart, and fit a line.
constexpr std::size_t kAbbreviatedDigits = 12;

// What follows the hash of a build with uncommitted changes.
constexpr std::string_view kDirty = "-dirty";

// What the build system gives for a commit outside a git checkout.
constexpr std::string_view kUnknown = "unknown";

}  // namespace

Build Abbreviated(const Build& build) {
  std::string_view hash = build.commit;
  if (hash == kUnknown) {
    hash = {};
  }
  std::string_view mark;
  if (hash.ends_with(kDirty)) {
    mark = kDirty;
    hash.remove_suffix(kDirty.size());
  }
  return {
      .version = build.version,
      .commit = std::format("{}{}", hash.substr(0, kAbbreviatedDigits), mark),
  };
}

std::string FormatBuild(const Build& build) {
  return std::format("umbra {} built from {}", build.version, build.commit);
}

}  // namespace umbra::base::core
