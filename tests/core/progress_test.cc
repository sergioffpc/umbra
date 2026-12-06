// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the phases of a render as a user sees them on stderr, and the time
// each one measures (docs/adr/0023-phases-are-timed-and-reported.md): a
// phase's "done." line shows its counts, its time and its sizes, one phase
// shows its line at a time, and a phase that finished earlier than it was
// told reports when its work ended.
//
// The phases write to file descriptor 2, so each test points that
// descriptor at a file of its own in memory (memfd_create) for its
// duration, with dup2, and reads the lines back from the file. Since that file
// is no terminal, progress is shown as it is in a log or a pipe: a line at
// every 10% of the work and the phase's last line, which makes the output
// deterministic. The suffix a cancel's countdown ends the line with shows
// only on a terminal: its test points stderr at a pseudo-terminal instead.

#include "umbra/core/progress.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <regex>
#include <string>
#include <system_error>
#include <thread>

namespace umbra::core {
namespace {

using std::chrono::milliseconds;
using Clock = std::chrono::steady_clock;

// How long a test waits for a timer thread to write a line it expects: far
// longer than the 100 ms between its looks at the work, so that only a line
// that never comes runs out of it.
constexpr milliseconds kLineDeadline{5000};

// Points stderr at a file in memory from its construction to its
// destruction, so that what the phases write lands in the file, not on the
// terminal, and can be read back.
class StderrCapture {
 public:
  StderrCapture()
      : file_(memfd_create("umbra_progress_test", MFD_CLOEXEC)),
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
  [[nodiscard]] bool HasWrittenWithin(const std::string& text,
                                      milliseconds deadline) const {
    const auto end = Clock::now() + deadline;
    while (!Text().contains(text)) {
      if (Clock::now() > end) {
        return false;
      }
      std::this_thread::sleep_for(milliseconds{5});
    }
    return true;
  }

 private:
  // The file stderr points at; negative if it could not be made.
  int file_;
  // A copy of the descriptor stderr pointed at before, to point it back.
  int saved_;
};

// Shows progress, captured, as -q is not given; hides it again after, as
// it is before ConfigureProgress, so that other tests write nothing.
class ProgressPhaseTest : public testing::Test {
 protected:
  // After the capture is made, so that stderr is seen as no terminal.
  void SetUp() override { ConfigureProgress(ProgressDisplay::kShown); }
  void TearDown() override { ConfigureProgress(ProgressDisplay::kHidden); }

  // What the test's phases have written.
  [[nodiscard]] const StderrCapture& Capture() const { return capture_; }

 private:
  // Stderr, for the whole test.
  StderrCapture capture_;
};

// The milliseconds of a time shown as "<n> ms" in the first match of
// `pattern`, whose first group is n; -1 when nothing matches.
std::int64_t ShownMilliseconds(const std::string& text,
                               const std::regex& pattern) {
  std::smatch match;
  if (!std::regex_search(text, match, pattern)) {
    return -1;
  }
  const std::string digits = match.str(1);
  std::int64_t milliseconds = -1;
  const auto [end, error] =
      std::from_chars(std::to_address(digits.begin()),
                      std::to_address(digits.end()), milliseconds);
  return error == std::errc{} ? milliseconds : -1;
}

// A running phase writes its count and percentage at each further tenth of
// its total: 7 of 12 is 58%, rounded down. Once finished it has done all its
// work, so its last line shows the total however little Add counted; then the
// time it took, which is the time Finish gives the caller to keep (one time per
// phase, in the line, the summary and the report); then the sizes it was given,
// a count with thousands separated and bytes in binary units (33,135,820 bytes
// are 31.6 MiB).
TEST_F(ProgressPhaseTest, FinishedLineShowsCountsTimeAndSizes) {
  ProgressPhase phase("Syncing scene", "prims", 12);
  phase.Add(7);
  ASSERT_TRUE(Capture().HasWrittenWithin("Syncing scene:  58% (7/12 prims)\n",
                                         kLineDeadline))
      << Capture().Text();
  std::this_thread::sleep_for(milliseconds{20});
  const auto time = phase.Finish({
      {.value = 1204, .noun = "prims", .unit = SizeUnit::kCount},
      {.value = 33135820, .noun = "", .unit = SizeUnit::kBytes},
  });

  const std::string text = Capture().Text();
  const std::regex line(
      R"(^Syncing scene:  58% \(7/12 prims\)\n)"
      R"(Syncing scene: 100% \(12/12 prims\), (\d+) ms, 1,204 prims, )"
      R"(31\.6 MiB, done\.\n$)");
  ASSERT_TRUE(std::regex_match(text, line)) << text;
  // The line shows whole milliseconds of the time handed back, which spans
  // at least the 20 ms the phase slept.
  EXPECT_GE(time, milliseconds{20});
  const std::int64_t shown = ShownMilliseconds(text, line);
  EXPECT_NEAR(static_cast<double>(shown), time.count() * 1000.0, 1.0);
}

// Two phases run side by side, as the renders of two products whose
// devices overlap them; the second is ProgressLine::kLater. Two lines
// redrawn at once would clobber each other on a terminal, so only the
// first shows its line: the second writes nothing, though its work goes on,
// until ShowLine is called once the first has finished. Its time still runs
// from its construction, since its work began there.
TEST_F(ProgressPhaseTest, LaterPhaseWaitsForShowLine) {
  const auto before = Clock::now();
  ProgressPhase first("Rendering a.exr", "spp", 4);
  ProgressPhase second("Rendering b.exr", "spp", 10, ProgressRate::kHidden,
                       ProgressLine::kLater);
  second.Add(5);
  // Several of the 100 ms intervals at which a shown line would be written.
  std::this_thread::sleep_for(milliseconds{300});
  EXPECT_FALSE(Capture().Text().contains("b.exr")) << Capture().Text();

  first.Add(4);
  static_cast<void>(first.Finish());
  second.ShowLine();
  // The work counted before ShowLine shows at once: 5 of 10 is 50%.
  ASSERT_TRUE(Capture().HasWrittenWithin("Rendering b.exr:  50% (5/10 spp)\n",
                                         kLineDeadline))
      << Capture().Text();
  second.Add(5);
  const auto time = second.Finish();

  const std::regex lines(
      R"(^Rendering a\.exr: 100% \(4/4 spp\), \d+ ms, done\.\n)"
      R"(Rendering b\.exr:  50% \(5/10 spp\)\n)"
      R"(Rendering b\.exr: 100% \(10/10 spp\), \d+ ms, done\.\n$)");
  EXPECT_TRUE(std::regex_match(Capture().Text(), lines)) << Capture().Text();
  EXPECT_GE(time, milliseconds{300});
  EXPECT_LE(time, Clock::now() - before);
}

// A phase whose work ended on another thread is finished by its owner
// later, once the lines before its own are written: FinishAt is given the
// clock reading taken as the work ended, and the phase reports the time
// from its construction to then, not to the call, both in its line and to
// the caller. Asked again, it keeps that time.
TEST_F(ProgressPhaseTest, FinishAtReportsTheTimeTheWorkEnded) {
  const auto before = Clock::now();
  ProgressPhase phase("Denoising beauty.exr", "pixels", 64);
  phase.Add(64);
  std::this_thread::sleep_for(milliseconds{300});
  const auto time = phase.FinishAt(before + milliseconds{120});

  // The phase began just after `before`, so its time is at most 120 ms and
  // far below the 300 ms that had passed when FinishAt was called.
  EXPECT_LE(time, milliseconds{120});
  EXPECT_GT(time, milliseconds{100});
  const std::regex line(
      R"(^Denoising beauty\.exr: 100% \(64/64 pixels\), (\d+) ms, done\.\n$)");
  const std::string text = Capture().Text();
  ASSERT_TRUE(std::regex_match(text, line)) << text;
  const std::int64_t shown = ShownMilliseconds(text, line);
  EXPECT_GE(shown, 100);
  EXPECT_LE(shown, 120);
  EXPECT_EQ(phase.Finish(), time);
  EXPECT_EQ(Capture().Text(), text);
}

// A suffix shows only on a line drawn in place: off a terminal, as here,
// the phases' lines carry none, and setting one writes nothing.
TEST_F(ProgressPhaseTest, ASuffixShowsOnlyOnATerminal) {
  EXPECT_FALSE(IsProgressLineDrawn());
  SetProgressSuffix("Ctrl-C again within 3 s to cancel");
  ProgressPhase phase("Rendering a.exr", "passes", 10);
  phase.Add(5);
  ASSERT_TRUE(Capture().HasWrittenWithin(
      "Rendering a.exr:  50% (5/10 passes)\n", kLineDeadline))
      << Capture().Text();
  phase.Add(5);
  static_cast<void>(phase.Finish());
  SetProgressSuffix({});
  EXPECT_FALSE(Capture().Text().contains("Ctrl-C")) << Capture().Text();
}

// Points stderr at a pseudo-terminal of `columns` columns from its
// construction to its destruction, and reads what is drawn on it.
class StderrTerminal {
 public:
  explicit StderrTerminal(std::uint16_t columns)
      : main_(posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK)),
        saved_(dup(STDERR_FILENO)) {
    if (main_ < 0 || grantpt(main_) != 0 || unlockpt(main_) != 0) {
      return;
    }
    const char* const name = ptsname(main_);
    if (name == nullptr) {
      return;
    }
    terminal_ = open(name, O_RDWR | O_NOCTTY);
    if (terminal_ < 0) {
      return;
    }
    winsize size{};
    size.ws_col = columns;
    size.ws_row = 24;
    ioctl(main_, TIOCSWINSZ, &size);
    static_cast<void>(std::fflush(stderr));
    dup2(terminal_, STDERR_FILENO);
  }
  StderrTerminal(const StderrTerminal&) = delete;
  StderrTerminal& operator=(const StderrTerminal&) = delete;
  StderrTerminal(StderrTerminal&&) = delete;
  StderrTerminal& operator=(StderrTerminal&&) = delete;
  // Points stderr back where it was, and closes the terminal.
  ~StderrTerminal() {
    static_cast<void>(std::fflush(stderr));
    dup2(saved_, STDERR_FILENO);
    close(saved_);
    if (terminal_ >= 0) {
      close(terminal_);
    }
    if (main_ >= 0) {
      close(main_);
    }
  }

  // Whether the terminal could be made: a container may have none.
  [[nodiscard]] bool IsOpen() const { return terminal_ >= 0; }

  // Whether `text` is drawn within `deadline`, reading what the terminal
  // received every few milliseconds until it is.
  [[nodiscard]] bool HasDrawnWithin(const std::string& text,
                                    milliseconds deadline) {
    const auto end = Clock::now() + deadline;
    for (;;) {
      std::array<char, 4096> chunk{};
      const auto read = ::read(main_, chunk.data(), chunk.size());
      if (read > 0) {
        drawn_.append(chunk.data(), static_cast<std::size_t>(read));
      }
      if (drawn_.contains(text)) {
        return true;
      }
      if (Clock::now() > end) {
        return false;
      }
      std::this_thread::sleep_for(milliseconds{5});
    }
  }

  // Forgets what was drawn so far.
  void Forget() { drawn_.clear(); }

  // Everything drawn since the construction or Forget.
  [[nodiscard]] const std::string& drawn() const { return drawn_; }

 private:
  // The main side, which reads what is written to the terminal.
  int main_;
  // A copy of the descriptor stderr pointed at before, to point it back.
  int saved_;
  // The terminal side, which stderr points at; negative until it opens.
  int terminal_ = -1;
  // What the terminal received so far.
  std::string drawn_;
};

// On a terminal, a suffix ends the line drawn in place, after " | ", and
// goes when it is taken away. The line is cut to the terminal's width
// before the suffix, which shows whole: 50 columns, one kept free, leave
// 13 of the line before the 36 of " | " and the suffix.
TEST(ProgressSuffixTest, EndsTheLineDrawnOnATerminalWhole) {
  StderrTerminal terminal(50);
  if (!terminal.IsOpen()) {
    GTEST_SKIP() << "no pseudo-terminal";
  }
  ConfigureProgress(ProgressDisplay::kShown);
  EXPECT_TRUE(IsProgressLineDrawn());
  {
    ProgressPhase phase("Rendering a.exr", "passes", 64);
    phase.Add(8);
    SetProgressSuffix("Ctrl-C again within 3 s to cancel");
    EXPECT_TRUE(terminal.HasDrawnWithin(
        "\rRendering a.e | Ctrl-C again within 3 s to cancel\x1b[K",
        kLineDeadline))
        << terminal.drawn();
    SetProgressSuffix({});
    terminal.Forget();
    EXPECT_TRUE(terminal.HasDrawnWithin(
        "\rRendering a.exr:  12% (8/64 passes)\x1b[K", kLineDeadline))
        << terminal.drawn();
    phase.Add(56);
    static_cast<void>(phase.Finish());
  }
  ConfigureProgress(ProgressDisplay::kHidden);
  EXPECT_FALSE(terminal.drawn().contains("Ctrl-C")) << terminal.drawn();
}

}  // namespace
}  // namespace umbra::core
