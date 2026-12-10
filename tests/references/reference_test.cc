// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The reference image tests: each reference scene of tests/references/,
// rendered by the built umbra executable on the CPU device, matches its
// reference within the tolerance of deterministic output
// (reference_image.h). A reference holds every pixel of a render that a
// review accepted, so a change that moves any pixel beyond what the
// rounding of another architecture or preset moves it fails here, whatever
// it changed: a pixel filter's weight, a camera ray's direction, the order
// of two samples. The tests that check a property of a render say it is
// right in what they check; this says that nothing else changed.
//
// A failure says how many pixels failed, the greatest error and where it
// is, and writes three files under the build tree's reference-failures/
// directory, <scene>/rendered.exr, reference.exr and difference.exr, which
// tev opens side by side (no difference when the two differ in channels,
// resolution or data window, which leave no pixel to subtract); CI keeps
// them as an artifact of the job. A pass
// removes the files of an earlier failure. When the change is intended, the
// references are rewritten with `python3 -m forge check --references` and
// reviewed in the pull request (CONTRIBUTING.md, Testing policy).

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <system_error>

#include "reference_image.h"
#include "reference_scene.h"

// Defined when ThreadSanitizer instruments the build: OpenUSD registers its
// plugins on oneTBB through synchronization TSan cannot see in the
// uninstrumented OpenUSD libraries, so under it umbra runs OpenUSD's work on
// one thread, which needs no such synchronization.
#ifdef __has_feature
#if __has_feature(thread_sanitizer)
#define UMBRA_REFERENCE_TEST_UNDER_TSAN
#endif
#endif

namespace umbra::references {
namespace {

class ReferenceTest : public testing::TestWithParam<std::string> {
 protected:
  void SetUp() override {
#ifdef UMBRA_REFERENCE_TEST_UNDER_TSAN
    // Read by OpenUSD as its libraries load; the umbra spawned inherits it.
    // NOLINTNEXTLINE(concurrency-mt-unsafe): no thread of the test runs yet.
    ASSERT_EQ(setenv("PXR_WORK_THREAD_LIMIT", "1", 1), 0);
#endif
    scratch_ = std::filesystem::temp_directory_path() /
               std::format("umbra-reference-{}-{}", getpid(), GetParam());
    std::filesystem::remove_all(scratch_);
    failures_ = std::filesystem::path(UMBRA_REFERENCE_FAILURES) / GetParam();
    std::filesystem::remove_all(failures_);
  }

  void TearDown() override {
    std::error_code ignored;
    std::filesystem::remove_all(scratch_, ignored);
  }

  // Writes the render, the reference and their difference under
  // failures_, and gives where.
  [[nodiscard]] std::string KeepFailure(const std::filesystem::path& rendered,
                                        const Image& render,
                                        const Image& reference,
                                        const Verdict& verdict) const {
    std::filesystem::create_directories(failures_);
    std::filesystem::copy_file(
        rendered, failures_ / "rendered.exr",
        std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(
        ReferenceOf(GetParam()), failures_ / "reference.exr",
        std::filesystem::copy_options::overwrite_existing);
    if (verdict.mismatch.empty()) {
      EXPECT_TRUE(WriteImage(Difference(render, reference),
                             failures_ / "difference.exr")
                      .has_value());
    }
    return failures_.string();
  }

  // Where the scene renders, removed after the test.
  std::filesystem::path scratch_;
  // Where a failure keeps its files, in the build tree.
  std::filesystem::path failures_;
};

// The scene renders as its reference, within the tolerance.
TEST_P(ReferenceTest, RendersAsItsReference) {
  const std::filesystem::path reference_file = ReferenceOf(GetParam());
  ASSERT_TRUE(std::filesystem::exists(reference_file))
      << reference_file.string()
      << " does not exist: write it with python3 -m forge check --references";
  const auto reference = ReadImage(reference_file);
  ASSERT_TRUE(reference.has_value()) << reference.error();
  const auto rendered = RenderScene(GetParam(), scratch_);
  ASSERT_TRUE(rendered.has_value()) << rendered.error();
  const auto render = ReadImage(*rendered);
  ASSERT_TRUE(render.has_value()) << render.error();

  const Verdict verdict = Compare(*render, *reference, kDeterministic);
  // Printed on a pass too, so that a log shows what the tolerance absorbed.
  std::cout << GetParam() << ": " << Describe(verdict) << "\n";
  if (!verdict.Passed()) {
    ADD_FAILURE() << GetParam()
                  << " does not render as its reference: " << Describe(verdict)
                  << "; see "
                  << KeepFailure(*rendered, *render, *reference, verdict);
  }
}

INSTANTIATE_TEST_SUITE_P(Scenes, ReferenceTest, testing::ValuesIn(SceneNames()),
                         [](const testing::TestParamInfo<std::string>& info) {
                           return info.param;
                         });

}  // namespace
}  // namespace umbra::references
