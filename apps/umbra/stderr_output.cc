// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stderr writer that the log and progress outputs share. It keeps the
// progress line below everything else on the terminal. See
// apps/umbra/stderr_output.h for its contract.
//
// A terminal takes text and commands in one stream of bytes. The writer uses
// these commands:
//
//   \r         moves the cursor to the start of its line
//   ESC [ n A  moves the cursor n lines up
//   ESC [ K    clears from the cursor to the end of the line
//   ESC [ J    clears from the cursor to the end of the screen
//   ESC [ 0 m  ends every style, such as reverse video
//
// The last four are escape sequences: the byte ESC, then a few characters that
// do not show. The points below say how the writer uses them.
//
// 1. Locking. One mutex orders every write to stderr that the progress line
//    may affect. The line shown is kept under that mutex.
// 2. A diagnostic, such as a log line. The writer returns to the start of the
//    progress line and clears it. Then it writes the diagnostic's lines and the
//    progress line again. All of that is one write(2).
// 3. Drawing. The writer returns to the start of the line and writes the
//    progress line, cut to the terminal's width. Then it clears what an older,
//    longer line left. The cut counts one column per UTF-8 code point, and none
//    for an escape sequence. It falls between code points and escape sequences,
//    so it never writes half of either. A line cut after a style began ends
//    with a reset of every style, so the clear after it keeps the terminal's
//    colors.
// 4. Ending. The writer writes the last line and a newline, and forgets the
//    line. Later output starts below it.
// 5. A suffix. While a suffix is set, it ends every line drawn, after " | ".
//    The line is cut first, so the suffix shows whole on a terminal wide enough
//    for it. Setting a suffix draws the line shown again at once. While no
//    phase draws a line, the suffix is the whole line, without the " | ".
//    Taking the suffix away then clears it.
// 6. Lines below. Lines may follow the progress line, each cut to the
//    terminal's width. The cursor then rests at the end of the last one. A
//    redraw, a diagnostic or an end first moves the cursor up to the progress
//    line. A diagnostic and an end clear down to the screen's end, and a redraw
//    with fewer lines below clears what the older ones left.
// 7. Another process's line. On a terminal, a diagnostic still returns to the
//    start of the line and clears it, even when this process shows no progress
//    line:
//    a. Another process on the same terminal may show a line there, with no
//       newline at its end.
//    b. The diagnostic then takes that line whole.
//    c. When no line is shown, the cursor is at the start of an empty line. The
//       clear then changes nothing.
// 8. One writer for a block. Point 7 holds for a progress line alone. With
//    lines below it, another process's diagnostic takes the last of them, and
//    leaves the cursor one line lower. The owner's next redraw then lands one
//    line low: it leaves a stale progress line above, and covers the
//    diagnostic. So while a process draws its progress on a terminal, it alone
//    writes there. An example is `umbra render`, the coordinator node, and the
//    render node that it forks:
//    a. The render node's stderr is a pipe to the coordinator node, not the
//       terminal.
//    b. The coordinator node relays the pipe: it writes each line of the render
//       node as a diagnostic of its own (stderr_relay.h).
//    c. The render node's writer finds no terminal. So it writes its lines
//       plain, with no carriage return and no clear.
// 9. What stderr is. The writer asks once whether stderr is a terminal, at its
//    first diagnostic. ForgetStderr has it ask again, for a process that points
//    its stderr at another file.

#include "stderr_output.h"

#include <asm-generic/ioctls.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/safety.h"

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

// The length of the escape sequence that starts `text`, or 0 when none
// does. A control sequence, such as the reverse video of a marked figure,
// is ESC [, then parameter and intermediate bytes, then a final byte from
// @ to ~ (ECMA-48, section 5.4). A sequence that `text` ends before its
// final byte runs to the end of `text`.
std::size_t EscapeLength(std::string_view text) {
  if (!text.starts_with("\x1b[")) {
    return 0;
  }
  const std::size_t final_byte = text.find_first_of(
      "@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~", 2);
  return final_byte == std::string_view::npos ? text.size() : final_byte + 1;
}

// The leading part of UTF-8 `text` that takes at most `count` columns, each
// code point one (RFC 3629, section 3). An escape sequence takes none, and
// is kept whole. The cut falls before the lead byte of the first code point
// past them, so no multi-byte sequence is split. Text that is not valid
// UTF-8 is not split further. A stray continuation byte counts as no code
// point, and is kept.
std::string_view FirstColumns(std::string_view text UMBRA_LIFETIMEBOUND,
                              std::size_t count) {
  std::size_t columns = 0;
  std::string_view rest = text;
  while (!rest.empty()) {
    if (const std::size_t escape = EscapeLength(rest); escape > 0) {
      rest.remove_prefix(escape);
      continue;
    }
    const bool starts_code_point = !IsContinuationByte(rest.front());
    if (starts_code_point && columns == count) {
      break;
    }
    if (starts_code_point) {
      ++columns;
    }
    rest.remove_prefix(1);
  }
  return text.substr(0, text.size() - rest.size());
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

// What the writer knows of the file that stderr is.
enum class StderrKind : std::uint8_t {
  // Nothing: the writer has not asked, or stderr may be another file since.
  kUnknown,
  // A terminal, which gives a meaning to a carriage return and the clear of
  // a line.
  kTerminal,
  // A file or a pipe, which keeps every byte as written.
  kPlain,
};

// The columns UTF-8 `text` takes: its code points, out of its escape
// sequences.
std::size_t Columns(std::string_view text) {
  std::size_t columns = 0;
  while (!text.empty()) {
    if (const std::size_t escape = EscapeLength(text); escape > 0) {
      text.remove_prefix(escape);
      continue;
    }
    if (!IsContinuationByte(text.front())) {
      ++columns;
    }
    text.remove_prefix(1);
  }
  return columns;
}

// `kept`, the leading part of `line`, ended by a reset of every style when
// it holds an escape sequence and `line` goes on past it. A style opened
// before the cut then never runs into the clear after the line.
std::string WithStyleReset(std::string_view kept, std::string_view line) {
  constexpr std::string_view kReset = "\x1b[0m";
  if (kept.size() < line.size() && kept.contains('\x1b')) {
    return std::format("{}{}", kept, kReset);
  }
  return std::string(kept);
}

// The progress line `line`, cut to the terminal's width. It ends with " | "
// and `suffix`, unless the suffix is empty. See FitColumns.
std::string FitTerminal(std::string_view line, std::string_view suffix) {
  const std::optional<std::size_t> columns = UsableColumns();
  if (!columns.has_value()) {
    return suffix.empty() ? std::string(line)
                          : std::format("{} | {}", line, suffix);
  }
  return FitColumns(line, suffix, *columns);
}

// The progress line shown on the terminal, and the writes that keep it below
// everything else. The line is empty when none is shown.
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

  // See ForgetStderr.
  void ForgetStderr() UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    stderr_ = StderrKind::kUnknown;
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
    if (!base_.empty() || !suffix_.empty() || !line_.empty()) {
      Redraw();
    }
  }

 private:
  // Whether stderr is a terminal. Asks the system when the writer does not
  // know, and keeps the answer.
  [[nodiscard]] bool IsTerminal() UMBRA_REQUIRES(mutex_) {
    if (stderr_ == StderrKind::kUnknown) {
      stderr_ = isatty(STDERR_FILENO) == 1 ? StderrKind::kTerminal
                                           : StderrKind::kPlain;
    }
    return stderr_ == StderrKind::kTerminal;
  }

  // Draws the phase's line, with the suffix, and the lines below it, in
  // place of those shown. Without a phase's line, draws the suffix alone, or
  // clears the line when there is no suffix either.
  void Redraw() UMBRA_REQUIRES(mutex_) {
    std::string output = ReturnUp(below_.size());
    const std::size_t shown_below = below_.size();
    line_ =
        base_.empty() ? FitTerminal(suffix_, {}) : FitTerminal(base_, suffix_);
    below_.clear();
    for (const std::string& below : below_base_) {
      below_.push_back(FitTerminal(below, {}));
    }
    output.append(line_.empty() ? std::string(kClearToEnd) : Block());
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
  // interleave. It is the last lock that a thread takes. A thread may log
  // while it holds a lock of its own, and nothing but the write to stderr
  // runs under this one.
  std::mutex mutex_;
  // What stderr is, as far as the writer knows.
  StderrKind stderr_ UMBRA_GUARDED_BY(mutex_) = StderrKind::kUnknown;
  // The line of the phase drawn, as the phase gave it. It is empty when no
  // line is drawn.
  std::string base_ UMBRA_GUARDED_BY(mutex_);
  // What ends every line drawn, after " | ", or shows alone. It is empty for
  // no suffix.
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

std::string FitColumns(std::string_view line, std::string_view suffix,
                       std::size_t columns) {
  const std::string tail =
      suffix.empty() ? std::string() : std::format(" | {}", suffix);
  const std::size_t tail_columns = Columns(tail);
  if (tail_columns < columns) {
    return WithStyleReset(FirstColumns(line, columns - tail_columns), line) +
           tail;
  }
  // A terminal too narrow for the suffix shows what fits of both.
  const std::string whole = std::string(line) + tail;
  return WithStyleReset(FirstColumns(whole, columns), whole);
}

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

void ForgetStderr() { Shown().ForgetStderr(); }

void DrawProgressLine(std::string_view line,
                      std::span<const std::string> below) {
  Shown().Draw(line, below);
}

void EndProgressLine(std::string_view line) { Shown().End(line); }

void SetProgressSuffix(std::string_view suffix) { Shown().SetSuffix(suffix); }

}  // namespace umbra::diagnostics
