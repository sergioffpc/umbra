// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads back what a test writes on stderr.
//
// umbra writes its log and its progress on stderr. A test wants to compare that
// text with what it should be. So StderrCapture makes a file that lives only in
// memory (memfd_create), and points stderr at it (dup2) while the test runs.
// The test then reads the file. The file is not a terminal, so umbra writes as
// it does to a log file or a pipe.

#pragma once

#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::umbra {

// Points stderr at a file in memory from its construction to its
// destruction. What umbra writes lands in the file, not on the terminal,
// and can be read back.
class StderrCapture {
 public:
  StderrCapture()
      : file_(memfd_create("umbra_diagnostics_test", MFD_CLOEXEC)),
        saved_(dup(STDERR_FILENO)) {
    static_cast<void>(std::fflush(stderr));
    // Without the file, stderr stays as it is, and the test sees no lines.
    if (file_ >= 0) {
      dup2(file_, STDERR_FILENO);
    }
  }
  StderrCapture(const StderrCapture&) = delete;
  StderrCapture& operator=(const StderrCapture&) = delete;
  StderrCapture(StderrCapture&&) = delete;
  StderrCapture& operator=(StderrCapture&&) = delete;
  // Points stderr back where it was, and frees the file.
  ~StderrCapture() {
    static_cast<void>(std::fflush(stderr));
    dup2(saved_, STDERR_FILENO);
    close(saved_);
    close(file_);
  }

  // Everything written to stderr since the construction.
  [[nodiscard]] std::string Text() const {
    std::string text;
    std::array<char, 4096> chunk{};
    std::int64_t offset = 0;
    for (;;) {
      const auto read = pread(file_, chunk.data(), chunk.size(), offset);
      if (read <= 0) {
        return text;
      }
      text.append(chunk.data(), static_cast<std::size_t>(read));
      offset += read;
    }
  }

  // Whether `text` is written before `deadline` passes. It looks again
  // every 5 ms until the text shows.
  [[nodiscard]] bool HasWrittenWithin(
      const std::string& text, std::chrono::milliseconds deadline) const {
    const auto end = std::chrono::steady_clock::now() + deadline;
    while (!Text().contains(text)) {
      if (std::chrono::steady_clock::now() > end) {
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    return true;
  }

 private:
  // The file that stderr points at. It is negative if it could not be made.
  int file_;
  // A copy of stderr's earlier descriptor, to point stderr back at it.
  int saved_;
};

}  // namespace umbra::umbra

UMBRA_ASSUME_NONNULL_END
