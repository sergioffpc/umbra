// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stderr of a test of umbra's diagnostics, pointed at a file in memory
// (memfd_create) with dup2 for the test's duration, so that what umbra
// writes there can be read back. The file is no terminal, so umbra writes
// as it does in a log or a pipe.

#ifndef UMBRA_TESTS_UMBRA_STDERR_CAPTURE_H_
#define UMBRA_TESTS_UMBRA_STDERR_CAPTURE_H_

#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::umbra {

// Points stderr at a file in memory from its construction to its
// destruction, so that what umbra writes lands in the file, not on the
// terminal, and can be read back.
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

  // Whether `text` was written by the time `deadline` has passed, looking
  // again every few milliseconds until it is.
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
  // The file stderr points at; negative if it could not be made.
  int file_;
  // A copy of the descriptor stderr pointed at before, to point it back.
  int saved_;
};

}  // namespace umbra::umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_TESTS_UMBRA_STDERR_CAPTURE_H_
