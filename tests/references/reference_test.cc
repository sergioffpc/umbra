// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The reference tests. Each one renders a reference scene of tests/references/
// with the built umbra executable, on the CPU device. The render must match the
// scene's reference image, a picture that review accepted, within a small
// tolerance (reference_image.h).
//
// What it shows. A test of one property says that the render is right in that
// property. A reference test says that nothing else changed. It finds any
// change that moves a pixel further than rounding does, whatever its cause: how
// much a sample counts, the direction of a ray, or the order of two samples.
//
// When a test fails, it says how many pixels fail, the greatest error and where
// it is. It also writes three files in the build tree, under
// reference-failures/<scene>/. tev, an image viewer, opens them side by side:
//
// - rendered.exr, the render;
// - reference.exr, the reference image;
// - difference.exr, how much each value differs.
//
// There is no difference.exr when the two images have other channels, another
// resolution or another data window, since then no pixels line up to subtract.
// CI keeps the files as an artifact of the job. The next run of the test
// removes them.
//
// When a change of the image is intended, `python3 -m forge check --references`
// renders the reference images again and writes them. Review then looks at them
// in the pull request (CONTRIBUTING.md, Testing policy).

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

// Defined when the build has ThreadSanitizer, the tool that looks for errors
// between threads. OpenUSD registers its plugins on the threads of oneTBB. The
// OpenUSD libraries are not built with ThreadSanitizer, so it cannot see how
// those threads wait for one another. It would report errors that are none. So
// under ThreadSanitizer, umbra runs OpenUSD's work on one thread.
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
    // OpenUSD reads the variable as its libraries load. The spawned umbra
    // inherits it.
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

  // Writes the render, the reference image and their difference under
  // failures_, and returns that directory's path.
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

  // The directory the scene renders into. TearDown removes it.
  std::filesystem::path scratch_;
  // The directory where a failure keeps its files, in the build tree.
  std::filesystem::path failures_;
};

// A reference scene renders as its reference image, within the tolerance of
// deterministic output. The case is each scene of tests/references/, rendered
// by umbra on the CPU device.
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
  // The verdict prints on a pass too, so that a log shows what the tolerance
  // absorbs.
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
