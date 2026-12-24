// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A directory of a test's own, for the tests of checkpoint and directory, which
// write run directories and checkpoints. The directory starts empty, under
// GoogleTest's temporary directory. When the test ends, it is removed with all
// that it holds.

#pragma once

#include <gtest/gtest.h>
#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <format>
#include <system_error>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::checkpoint {

// The scratch directory of one test. The object removes the directory when
// destroyed.
class ScratchDirectory {
 public:
  // Creates the directory, empty. Its name holds the number of the process, and
  // a count of the directories that the process made. So two tests that run at
  // once, in two processes, never share a directory.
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
  // Removes the directory, with all it holds, as the test ends.
  ~ScratchDirectory() {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }

  // See path_.
  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  // The directory's absolute path, under GoogleTest's temporary directory.
  std::filesystem::path path_;
};

}  // namespace umbra::coordinator::checkpoint

UMBRA_ASSUME_NONNULL_END
