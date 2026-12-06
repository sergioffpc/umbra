// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stderr writer the logger and the progress reporter share, which keeps
// the progress line on the terminal's last line. Its contract: see
// src/core/stderr_output.h.
//
// 1. One mutex orders every write to stderr that the progress line may
//    affect, and the line shown is kept under it.
// 2. A diagnostic returns to the start of the line, clears it, writes its
//    own lines and then the progress line again, as one write(2).
// 3. Drawing the progress line returns to the start of the line, writes it
//    cut to the terminal's width and clears what an older, longer line left.
//    The cut counts one column per UTF-8 code point and falls between code
//    points, so that it never writes half of a multi-byte character.
// 4. Ending it writes the last line and a newline and forgets the line, so
//    that later output starts below it.
// 5. A suffix, while one is set, ends every line drawn, after " | ": the
//    line is cut first, so that the suffix shows whole on a terminal wide
//    enough for it. Setting one draws the line shown again at once.
// 6. On a terminal, a diagnostic of a process that shows no progress line
//    still returns to the start of the line and clears it: another process
//    on the same terminal, such as the `umbra render` whose render node
//    this process is, may show its progress line there, which ends in no
//    newline. The diagnostic then takes that line whole, and the other
//    process draws its progress line again below it at its next draw.
//    Without one shown, the cursor is at the start of an empty line, and
//    the clear changes nothing.

#include "stderr_output.h"

#include <asm-generic/ioctls.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/core/safety.h"

namespace umbra::core::internal {
namespace {

// Moves the cursor to the start of the line.
constexpr std::string_view kReturn = "\r";
// Clears from the cursor to the end of the line: the ANSI escape sequence
// Erase in Line, ESC [ K.
constexpr std::string_view kClearToEnd = "\x1b[K";

// Whether `byte` continues a UTF-8 sequence (0b10xxxxxx) rather than
// starting a code point: an ASCII byte or the lead byte of a multi-byte one.
constexpr bool IsContinuationByte(char byte) {
  return (static_cast<unsigned char>(byte) & 0b1100'0000U) == 0b1000'0000U;
}

// The leading part of UTF-8 `text` that holds at most `count` code points
// (RFC 3629, section 3), cut before the lead byte of the first code point
// past them, so that no multi-byte sequence is split. Text that is not valid
// UTF-8 is never split further: a stray continuation byte counts as no code
// point and is kept.
std::string_view FirstCodePoints(std::string_view text UMBRA_LIFETIMEBOUND,
                                 std::size_t count) {
  std::size_t code_points = 0;
  std::size_t offset = 0;
  for (const char byte : text) {
    const bool starts_code_point = !IsContinuationByte(byte);
    if (starts_code_point && code_points == count) {
      return text.substr(0, offset);
    }
    if (starts_code_point) {
      ++code_points;
    }
    ++offset;
  }
  return text;
}

// The columns of the terminal stderr is, less one, so that the terminal
// never wraps a line that fits them and a carriage return goes back to its
// start; none when the width is unknown: stderr is not a terminal, or one
// of width 0.
std::optional<std::size_t> UsableColumns() {
  winsize size{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): ioctl is variadic.
  if (ioctl(STDERR_FILENO, TIOCGWINSZ, &size) != 0 || size.ws_col == 0) {
    return std::nullopt;
  }
  return size.ws_col - std::size_t{1};
}

// Whether stderr is a terminal, asked once: where a carriage return and the
// clear of a line mean something.
bool IsTerminal() {
  static const bool kTerminal = isatty(STDERR_FILENO) == 1;
  return kTerminal;
}

// The code points of UTF-8 `text`: its bytes that are no continuation byte.
std::size_t CodePoints(std::string_view text) {
  return static_cast<std::size_t>(std::ranges::count_if(
      text, [](char byte) { return !IsContinuationByte(byte); }));
}

// The progress line `line`, ended by " | " and `suffix` unless it is empty,
// cut to the terminal's width. The line is cut before the suffix, so that
// the suffix shows whole whenever the terminal is wider than it. Each code
// point counts as one column: a wide character (CJK, most emoji) takes two
// on a terminal and a combining mark none, which this count does not know
// without a wcwidth table, so such a line can still wrap.
std::string FitTerminal(std::string_view line, std::string_view suffix) {
  const std::string tail =
      suffix.empty() ? std::string() : std::format(" | {}", suffix);
  const std::optional<std::size_t> columns = UsableColumns();
  if (!columns.has_value()) {
    return std::string(line) + tail;
  }
  const std::size_t tail_columns = CodePoints(tail);
  if (tail_columns < *columns) {
    return std::string(FirstCodePoints(line, *columns - tail_columns)) + tail;
  }
  // A terminal too narrow for the suffix shows what fits of both.
  std::string whole = std::string(line) + tail;
  whole.resize(FirstCodePoints(whole, *columns).size());
  return whole;
}

// The progress line shown on the terminal, empty when none is, and the
// writes that keep it on the last line.
class ProgressLine {
 public:
  // See WriteAboveProgressLine.
  void Write(std::string_view text) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    if (line_.empty() && !IsTerminal()) {
      WriteAll(STDERR_FILENO, text);
      return;
    }
    std::string output;
    output.append(kReturn).append(kClearToEnd).append(text).append(line_);
    WriteAll(STDERR_FILENO, output);
  }

  // See DrawProgressLine. The clear after the line erases the tail of a
  // longer line drawn before.
  void Draw(std::string_view line) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    base_ = line;
    Redraw();
  }

  // See EndProgressLine.
  void End(std::string_view line) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    base_.clear();
    line_.clear();
    std::string output;
    output.append(kReturn).append(line).append(kClearToEnd).append("\n");
    WriteAll(STDERR_FILENO, output);
  }

  // See SetProgressSuffix.
  void SetSuffix(std::string_view suffix) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    suffix_ = suffix;
    if (!base_.empty()) {
      Redraw();
    }
  }

 private:
  // Draws the phase's line, with the suffix, in place of the one shown.
  void Redraw() UMBRA_REQUIRES(mutex_) {
    line_ = FitTerminal(base_, suffix_);
    std::string output;
    output.append(kReturn).append(line_).append(kClearToEnd);
    WriteAll(STDERR_FILENO, output);
  }

  // Held for every write, so that writes from different threads never
  // interleave.
  std::mutex mutex_;
  // The line of the phase drawn, as it gave it; empty when none is.
  std::string base_ UMBRA_GUARDED_BY(mutex_);
  // What ends every line drawn, after " | "; empty for nothing.
  std::string suffix_ UMBRA_GUARDED_BY(mutex_);
  // The progress line shown, with its suffix, already cut to the
  // terminal's width; empty when none is.
  std::string line_ UMBRA_GUARDED_BY(mutex_);
};

// The process's one ProgressLine, made on first use.
ProgressLine& Shown() {
  static ProgressLine shown;
  return shown;
}

}  // namespace

void WriteAll(int output, std::string_view text) {
  while (!text.empty()) {
    const auto written = write(output, text.data(), text.size());
    // A write interrupted by a signal before it wrote anything is retried;
    // a short write goes on with the rest.
    if (written < 0 && errno == EINTR) {
      continue;
    }
    if (written <= 0) {
      return;
    }
    text.remove_prefix(static_cast<std::size_t>(written));
  }
}

void WriteAboveProgressLine(std::string_view text) { Shown().Write(text); }

void DrawProgressLine(std::string_view line) { Shown().Draw(line); }

void EndProgressLine(std::string_view line) { Shown().End(line); }

void SetProgressSuffix(std::string_view suffix) { Shown().SetSuffix(suffix); }

}  // namespace umbra::core::internal
