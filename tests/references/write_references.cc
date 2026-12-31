// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The program that writes the reference images. It renders every reference
// scene of tests/references/ with the built umbra executable, on the CPU
// device. It writes each render over its scene's reference image, <scene>.exr,
// in the source tree. reference_image.h says what a reference image is, and why
// the same render always writes the same bytes.
//
// Someone runs it when a change is meant to move the pictures, with
// `python3 -m forge check --references`. forge builds it with the release
// preset, the one preset that renders the reference images. Nothing else writes
// one, no test and no hook.
//
// What it does with each scene:
//
// 1. Render the scene under a scratch directory, in the system's temporary
//    directory.
// 2. Read the file that umbra wrote.
// 3. Write the image again as a reference image, over the scene's. umbra's own
//    file also holds the date and umbra's version, which change from one run or
//    release to the next.
// 4. Remove the scratch directory.
//
// The program stops at the first scene that fails, with exit status 1.

#include <unistd.h>

#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <print>
#include <string>
#include <system_error>

#include "reference_image.h"
#include "reference_scene.h"

namespace umbra::references {
namespace {

// Renders the scene `name` and writes its reference image. Returns whether
// it succeeds. On a failure, it prints why on stderr.
bool WriteReference(const std::string& name) {
  const std::filesystem::path scratch =
      std::filesystem::temp_directory_path() /
      std::format("umbra-write-references-{}-{}", getpid(), name);
  std::error_code ignored;
  std::filesystem::remove_all(scratch, ignored);
  const auto rendered = RenderScene(name, scratch);
  if (!rendered) {
    std::println(stderr, "error: {}", rendered.error());
    return false;
  }
  const auto image = ReadImage(*rendered);
  const std::filesystem::path reference = ReferenceOf(name);
  const auto written =
      image ? WriteImage(*image, reference)
            : std::expected<void, std::string>(std::unexpected(image.error()));
  std::filesystem::remove_all(scratch, ignored);
  if (!written) {
    std::println(stderr, "error: {}", written.error());
    return false;
  }
  std::println("Wrote {}", reference.string());
  return true;
}

}  // namespace
}  // namespace umbra::references

int main() {
  const auto names = umbra::references::SceneNames();
  if (names.empty()) {
    std::println(stderr, "error: no reference scene in {}",
                 umbra::references::ScenesDirectory().string());
    return 1;
  }
  for (const std::string& name : names) {
    if (!umbra::references::WriteReference(name)) {
      return 1;
    }
  }
  return 0;
}
