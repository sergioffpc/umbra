// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A directory of a test's own, in which the tests of the module resume write
// run directories and checkpoints: created empty under GoogleTest's
// temporary directory, and removed, with all it holds, when the test ends.

#ifndef UMBRA_TESTS_RESUME_SCRATCH_DIRECTORY_H_
#define UMBRA_TESTS_RESUME_SCRATCH_DIRECTORY_H_

#include <gtest/gtest.h>
#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <format>
#include <system_error>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::resume {

// The scratch directory of one test, which removes it when destroyed.
class ScratchDirectory {
 public:
  // Creates it, empty, named after the process and a count, so that tests
  // that run at once in other processes never share one.
  ScratchDirectory() {
    static std::atomic<int> count = 0;
    path_ = std::filesystem::path(::testing::TempDir()) /
            std::format("umbra_resume_{}_{}", ::getpid(), count++);
    std::error_code error;
    std::filesystem::remove_all(path_, error);
    std::filesystem::create_directories(path_, error);
    EXPECT_EQ(error, std::error_code()) << path_ << ": " << error.message();
  }
  ScratchDirectory(const ScratchDirectory&) = delete;
  ScratchDirectory& operator=(const ScratchDirectory&) = delete;
  ScratchDirectory(ScratchDirectory&&) = delete;
  ScratchDirectory& operator=(ScratchDirectory&&) = delete;
  // Removes it, with all it holds, as the test ends.
  ~ScratchDirectory() {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }

  // See path_.
  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  // Where it is: an absolute path under GoogleTest's temporary directory.
  std::filesystem::path path_;
};

}  // namespace umbra::resume

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_TESTS_RESUME_SCRATCH_DIRECTORY_H_
