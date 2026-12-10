// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The program that rewrites the reference images: it renders every
// reference scene of tests/references/ with the built umbra executable, on
// the CPU device, and writes each render as its scene's reference,
// <scene>.exr, in the source tree. `python3 -m forge check --references`
// runs it, built with the release preset, the one preset the references
// are rendered by; nothing else writes a reference, no test and no hook.
// What a reference holds, and why the same render always writes the same
// bytes, is in reference_image.h.
//
// How it runs: for each scene, render it under a scratch directory of the
// system's temporary directory, read the file umbra wrote, write it again
// as a reference over the scene's, then remove the scratch directory. It
// stops at the first scene that fails, with exit status 1.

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

// Renders the scene `name` and writes its reference; whether it could,
// with why not on stderr.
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
