// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stderr writer that the log and progress outputs share. It keeps the
// progress line on the terminal's last line. See apps/umbra/stderr_output.h
// for its contract.
//
// 1. Locking. One mutex orders every write to stderr that the progress line
//    may affect. The line shown is kept under that mutex.
// 2. A diagnostic. The writer returns to the start of the line and clears
//    it. Then it writes the diagnostic's lines and the progress line again.
//    All of that is one write(2).
// 3. Drawing. The writer returns to the start of the line and writes the
//    progress line, cut to the terminal's width. Then it clears what an
//    older, longer line left. The cut counts one column per UTF-8 code
//    point. It falls between code points, so it never writes half of a
//    multi-byte character.
// 4. Ending. The writer writes the last line and a newline, and forgets the
//    line. Later output starts below it.
// 5. A suffix. While a suffix is set, it ends every line drawn, after " | ".
//    The line is cut first, so the suffix shows whole on a terminal wide
//    enough for it. Setting a suffix draws the line shown again at once.
// 6. Lines below. Lines may follow the progress line, each cut to the
//    terminal's width. The cursor then rests at the end of the last one. A
//    redraw, a diagnostic or an end first moves the cursor up to the
//    progress line. A diagnostic and an end clear down to the screen's end,
//    and a redraw with fewer lines below clears what the older ones left.
// 7. Another process's line. On a terminal, a diagnostic still returns to
//    the start of the line and clears it, even when this process shows no
//    progress line:
//    a. Another process on the same terminal may show its progress line
//       there, with no newline at its end. An example is the
//       `umbra render` whose render node this process is.
//    b. The diagnostic then takes that line whole. The other process draws
//       its progress line again below it, at its next draw.
//    c. When no line is shown, the cursor is at the start of an empty line.
//       The clear then changes nothing.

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
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/safety.h"

namespace umbra::diagnostics {
namespace {

// Moves the cursor to the start of the line.
constexpr std::string_view kReturn = "\r";
// Clears from the cursor to the end of the line. It is the ANSI escape
// sequence Erase in Line, ESC [ K.
constexpr std::string_view kClearToEnd = "\x1b[K";
// Clears from the cursor to the end of the screen. It is the ANSI escape
// sequence Erase in Display, ESC [ J.
constexpr std::string_view kClearBelow = "\x1b[J";

// Moves the cursor to the start of the line, `lines` lines up. It is a
// return, then the ANSI escape sequence Cursor Up, ESC [ n A.
std::string ReturnUp(std::size_t lines) {
  return lines == 0 ? std::string(kReturn)
                    : std::format("{}\x1b[{}A", kReturn, lines);
}

// Whether `byte` continues a UTF-8 sequence, as 0b10xxxxxx. The other
// bytes start a code point: an ASCII byte, or the lead byte of a multi-byte
// sequence.
constexpr bool IsContinuationByte(char byte) {
  return (static_cast<unsigned char>(byte) & 0b1100'0000U) == 0b1000'0000U;
}

// The leading part of UTF-8 `text` that holds at most `count` code points
// (RFC 3629, section 3). The cut falls before the lead byte of the first
// code point past them, so no multi-byte sequence is split. Text that is not
// valid UTF-8 is not split further. A stray continuation byte counts as no
// code point, and is kept.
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

// The columns of stderr's terminal, less one. The terminal then never wraps
// a line that fits them, and a carriage return goes back to its start. It
// is absent when the width is unknown: stderr is not a terminal, or its
// width is 0.
std::optional<std::size_t> UsableColumns() {
  winsize size{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): ioctl is variadic.
  if (ioctl(STDERR_FILENO, TIOCGWINSZ, &size) != 0 || size.ws_col == 0) {
    return std::nullopt;
  }
  return size.ws_col - std::size_t{1};
}

// Whether stderr is a terminal, asked once. Only a terminal gives a meaning
// to a carriage return and the clear of a line.
bool IsTerminal() {
  static const bool kTerminal = isatty(STDERR_FILENO) == 1;
  return kTerminal;
}

// The count of code points in UTF-8 `text`: its bytes that are not
// continuation bytes.
std::size_t CodePoints(std::string_view text) {
  return static_cast<std::size_t>(std::ranges::count_if(
      text, [](char byte) { return !IsContinuationByte(byte); }));
}

// The progress line `line`, cut to the terminal's width. It ends with " | "
// and `suffix`, unless the suffix is empty. The line is cut before the
// suffix, so the suffix shows whole whenever the terminal is wider than it.
// Each code point counts as one column. On a terminal, a wide character
// (CJK, most emoji) takes two columns, and a combining mark none. This count
// has no wcwidth table to know that, so such a line can still wrap.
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

// The progress line shown on the terminal, and the writes that keep it on
// the last line. The line is empty when none is shown.
class ProgressLine {
 public:
  // See WriteAboveProgressLine.
  void Write(std::string_view text) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    if (line_.empty() && !IsTerminal()) {
      WriteAll(STDERR_FILENO, text);
      return;
    }
    std::string output = ReturnUp(below_.size());
    output.append(below_.empty() ? kClearToEnd : kClearBelow).append(text);
    output.append(Block());
    WriteAll(STDERR_FILENO, output);
  }

  // See DrawProgressLine. The clear after the line erases the tail of a
  // longer line drawn before.
  void Draw(std::string_view line, std::span<const std::string> below)
      UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    base_ = line;
    below_base_.assign(below.begin(), below.end());
    Redraw();
  }

  // See EndProgressLine.
  void End(std::string_view line) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    std::string output = ReturnUp(below_.size());
    output.append(line)
        .append(below_.empty() ? kClearToEnd : kClearBelow)
        .append("\n");
    base_.clear();
    line_.clear();
    below_base_.clear();
    below_.clear();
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
  // Draws the phase's line, with the suffix, and the lines below it, in
  // place of those shown.
  void Redraw() UMBRA_REQUIRES(mutex_) {
    std::string output = ReturnUp(below_.size());
    const std::size_t shown_below = below_.size();
    line_ = FitTerminal(base_, suffix_);
    below_.clear();
    for (const std::string& below : below_base_) {
      below_.push_back(FitTerminal(below, {}));
    }
    output.append(Block());
    if (below_.size() < shown_below) {
      output.append(kClearBelow);
    }
    WriteAll(STDERR_FILENO, output);
  }

  // The progress line and the lines below it, as shown, each followed by a
  // clear of what an older, longer line left. Empty when no line is shown.
  [[nodiscard]] std::string Block() const UMBRA_REQUIRES(mutex_) {
    if (line_.empty()) {
      return {};
    }
    std::string block = line_;
    block.append(kClearToEnd);
    for (const std::string& below : below_) {
      block.append("\n").append(below).append(kClearToEnd);
    }
    return block;
  }

  // Held for every write, so writes from different threads never
  // interleave.
  std::mutex mutex_;
  // The line of the phase drawn, as the phase gave it. It is empty when no
  // line is drawn.
  std::string base_ UMBRA_GUARDED_BY(mutex_);
  // What ends every line drawn, after " | ". It is empty for no suffix.
  std::string suffix_ UMBRA_GUARDED_BY(mutex_);
  // The progress line shown, with its suffix, already cut to the
  // terminal's width. It is empty when no line is shown.
  std::string line_ UMBRA_GUARDED_BY(mutex_);
  // The lines below the progress line, as the phase gave them.
  std::vector<std::string> below_base_ UMBRA_GUARDED_BY(mutex_);
  // The lines below the progress line, as shown: cut to the terminal's
  // width.
  std::vector<std::string> below_ UMBRA_GUARDED_BY(mutex_);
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
    // A write that a signal interrupts before it writes anything is retried.
    // After a short write, the loop writes the rest.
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

void DrawProgressLine(std::string_view line,
                      std::span<const std::string> below) {
  Shown().Draw(line, below);
}

void EndProgressLine(std::string_view line) { Shown().End(line); }

void SetProgressSuffix(std::string_view suffix) { Shown().SetSuffix(suffix); }

}  // namespace umbra::diagnostics
