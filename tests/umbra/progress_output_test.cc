// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the phases of a render as a user sees them on stderr
// (apps/umbra/progress_output.h). The tests check that:
// - a phase's "done." line shows its counts, its sizes, and the time that
//   the phase measured (docs/adr/0023-phases-are-timed-and-reported.md);
// - one phase shows its line at a time;
// - a phase finished after its work ended shows when the work ended;
// - a phase stopped by the user says it was cancelled or suspended;
// - the rate and the time left leave out the work that an earlier run did;
// - a notice ends the line drawn on a terminal, and is one line elsewhere;
// - the machine's lines follow the phase's line on a terminal only, and
//   the phase's last line erases them;
// - a figure that holds the render back is drawn in reverse video.
//
// Where the lines go. The phases write on stderr. Most tests point stderr at a
// file in memory, and read the lines back from it (stderr_capture.h). That file
// is not a terminal, so progress shows as it does in a log file or a pipe: a
// line at every 10% of the work, and the phase's last line.
//
// On a terminal, the line is redrawn in place, a notice ends it, and the
// machine's lines follow it. The tests of these point stderr at a
// pseudo-terminal instead. The kernel makes it, and it behaves as a terminal
// does, but the test itself reads what is drawn on it. A system without
// pseudo-terminals skips these tests.

#include "progress_output.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <system_error>
#include <thread>

#include "log_output.h"
#include "stderr_capture.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/machine/machine_sample.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::umbra {
namespace {

using ::umbra::base::diagnostic::LogLevel;
using ::umbra::base::diagnostic::PhaseStop;
using ::umbra::base::diagnostic::ProgressLine;
using ::umbra::base::diagnostic::ProgressPhase;
using ::umbra::base::diagnostic::ProgressRate;
using ::umbra::diagnostics::ConfigureLogging;
using ::umbra::diagnostics::ConfigureProgress;
using ::umbra::diagnostics::LogSettings;
using ::umbra::diagnostics::ParseLogSettings;
using ::umbra::diagnostics::ProgressDisplay;

using std::chrono::milliseconds;
using Clock = std::chrono::steady_clock;

// How long a test waits for a timer thread to write a line it expects. It
// is far longer than the 100 ms between the thread's looks at the work. So
// only a line that never comes runs out of it.
constexpr milliseconds kLineDeadline{5000};

// Shows progress into the capture, as without -q. After the test, it hides
// progress again, as before ConfigureProgress, so other tests write nothing.
class ProgressOutputTest : public testing::Test {
 protected:
  // Runs after the capture is made, so stderr is not seen as a terminal.
  void SetUp() override { ConfigureProgress(ProgressDisplay::kShown); }
  void TearDown() override { ConfigureProgress(ProgressDisplay::kHidden); }

  // What the test's phases have written.
  [[nodiscard]] const StderrCapture& Capture() const { return capture_; }

 private:
  // The capture of stderr, for the whole test.
  StderrCapture capture_;
};

// The milliseconds of a time shown as "<n> ms" in the first match of
// `pattern`, whose first group is n. It is -1 when nothing matches.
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

// A phase's lines show its counts, its time and its sizes:
// - A running phase writes its count and percentage at each further tenth
//   of its total. Here 7 of 12 is 58%, rounded down.
// - A finished phase did all its work. Its last line shows the total,
//   however little Add counted.
// - The last line shows the time that Finish returns to the caller. A phase
//   has one time, in the line, the summary and the report.
// - The last line ends with the sizes the phase was given. A count has its
//   thousands separated. Bytes are in binary units: 33,135,820 bytes are
//   31.6 MiB.
TEST_F(ProgressOutputTest, FinishedLineShowsCountsTimeAndSizes) {
  ProgressPhase phase("Syncing scene", "prims", 12);
  phase.Add(7);
  ASSERT_TRUE(Capture().HasWrittenWithin("Syncing scene:  58% (7/12 prims)\n",
                                         kLineDeadline))
      << Capture().Text();
  std::this_thread::sleep_for(milliseconds{20});
  const auto time = phase.Finish({
      {.value = std::uint64_t{1204}, .noun = "prims"},
      {.value = base::quantity::Bytes(33135820), .noun = ""},
  });

  const std::string text = Capture().Text();
  const std::regex line(
      R"(^Syncing scene:  58% \(7/12 prims\)\n)"
      R"(Syncing scene: 100% \(12/12 prims\), (\d+) ms, 1,204 prims, )"
      R"(31\.6 MiB, done\.\n$)");
  ASSERT_TRUE(std::regex_match(text, line)) << text;
  // The line shows the returned time in whole milliseconds. The time spans
  // at least the 20 ms that the phase slept.
  EXPECT_GE(time, milliseconds{20});
  const std::int64_t shown = ShownMilliseconds(text, line);
  EXPECT_NEAR(static_cast<double>(shown), time.count() * 1000.0, 1.0);
}

// Only one phase shows its line at a time. Two lines redrawn at once would
// clobber each other on a terminal. Here two phases run side by side, as
// the renders of two products whose devices overlap them. The second is
// ProgressLine::kLater. It writes nothing while its work goes on, until
// ShowLine is called after the first finishes. Its time still runs from its
// construction, where its work began.
TEST_F(ProgressOutputTest, LaterPhaseWaitsForShowLine) {
  const auto before = Clock::now();
  ProgressPhase first("Rendering a.exr", "spp", 4);
  ProgressPhase second("Rendering b.exr", "spp", 10, ProgressRate::kHidden,
                       ProgressLine::kLater);
  second.Add(5);
  // The sleep spans several of the 100 ms intervals at which a shown line
  // is written.
  std::this_thread::sleep_for(milliseconds{300});
  EXPECT_FALSE(Capture().Text().contains("b.exr")) << Capture().Text();

  first.Add(4);
  static_cast<void>(first.Finish());
  second.ShowLine();
  // The work counted before ShowLine shows at once. Here 5 of 10 is 50%.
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

// A phase reports the time until its work ended, not until the call that
// finishes it. The work may end on another thread. The owner then finishes
// the phase later, once the lines before its own are written. FinishAt
// takes the clock reading from when the work ended. The phase reports the
// time from its construction to then, in its line and to the caller. A
// later Finish returns the same time.
TEST_F(ProgressOutputTest, FinishAtReportsTheTimeTheWorkEnded) {
  const auto before = Clock::now();
  ProgressPhase phase("Denoising beauty.exr", "pixels", 64);
  phase.Add(64);
  std::this_thread::sleep_for(milliseconds{300});
  const auto time = phase.FinishAt(before + milliseconds{120});

  // The phase began just after `before`. So its time is at most 120 ms, far
  // below the 300 ms that passed before FinishAt was called.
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

// Off a terminal, a notice is one info line. It is written once, however
// often its text changes, and the phases' lines do not carry it. A notice
// set again after it was taken away is written again.
TEST_F(ProgressOutputTest, ANoticeIsOneLineOffATerminal) {
  ASSERT_TRUE(ConfigureLogging(LogSettings()).has_value());
  base::diagnostic::SetProgressNotice("Ctrl-C again within 5 s to cancel");
  ProgressPhase phase("Rendering a.exr", "passes", 10);
  base::diagnostic::SetProgressNotice("Ctrl-C again within 4 s to cancel");
  phase.Add(5);
  ASSERT_TRUE(Capture().HasWrittenWithin(
      "Rendering a.exr:  50% (5/10 passes)\n", kLineDeadline))
      << Capture().Text();
  phase.Add(5);
  static_cast<void>(phase.Finish());
  base::diagnostic::SetProgressNotice({});
  base::diagnostic::SetProgressNotice("Ctrl-C again within 5 s to cancel");
  base::diagnostic::SetProgressNotice({});

  const std::regex lines(
      R"(^Ctrl-C again within 5 s to cancel\n)"
      R"(Rendering a\.exr:  50% \(5/10 passes\)\n)"
      R"(Rendering a\.exr: 100% \(10/10 passes\), \d+ ms, done\.\n)"
      R"(Ctrl-C again within 5 s to cancel\n$)");
  EXPECT_TRUE(std::regex_match(Capture().Text(), lines)) << Capture().Text();
}

// A phase left unfinished ends with its "failed." line, which shows the
// work it had done. Here the phase is destroyed as on an error, at 1 of 4.
TEST_F(ProgressOutputTest, AnUnfinishedPhaseEndsFailed) {
  {
    ProgressPhase phase("Loading stage", "layers", 4);
    phase.Add(1);
  }
  // The timer thread may write the 25% line first.
  const std::regex lines(R"(^(Loading stage:  25% \(1/4 layers\)\n)?)"
                         R"(Loading stage:  25% \(1/4 layers\), failed\.\n$)");
  EXPECT_TRUE(std::regex_match(Capture().Text(), lines)) << Capture().Text();
}

// A phase stopped by the user ends with its "cancelled." or "suspended."
// line, which shows the work it had done, and not with "failed.". Here
// two renders stop at 31 of 256 spp.
TEST_F(ProgressOutputTest, AStoppedPhaseEndsCancelledOrSuspended) {
  {
    ProgressPhase phase("Rendering a.exr", "spp", 256);
    phase.Add(31);
    phase.Stop(PhaseStop::kCancelled);
  }
  {
    ProgressPhase phase("Rendering b.exr", "spp", 256);
    phase.Add(31);
    phase.Stop(PhaseStop::kSuspended);
  }
  // The timer thread may write the 12% line first.
  const std::regex lines(
      R"(^(Rendering a\.exr:  12% \(31/256 spp\)\n)?)"
      R"(Rendering a\.exr:  12% \(31/256 spp\), cancelled\.\n)"
      R"((Rendering b\.exr:  12% \(31/256 spp\)\n)?)"
      R"(Rendering b\.exr:  12% \(31/256 spp\), suspended\.\n$)");
  EXPECT_TRUE(std::regex_match(Capture().Text(), lines)) << Capture().Text();
}

// With progress hidden, as with -q, a phase writes nothing but is still
// timed. A notice is an info line, as off a terminal, and -q hides that
// too.
TEST(HiddenProgressTest, WritesNothing) {
  ASSERT_TRUE(ConfigureLogging(LogSettings(LogLevel::kError)).has_value());
  const StderrCapture capture;
  ConfigureProgress(ProgressDisplay::kHidden);
  ProgressPhase phase("Syncing scene", "prims", 2);
  phase.Add(2);
  std::this_thread::sleep_for(milliseconds{150});
  EXPECT_GT(phase.Finish(), milliseconds{100});
  base::diagnostic::SetProgressNotice("Ctrl-C again within 5 s to cancel");
  base::diagnostic::SetProgressNotice({});
  EXPECT_EQ(capture.Text(), "");
  ASSERT_TRUE(ConfigureLogging(LogSettings()).has_value());
}

// With progress hidden by -q, UMBRA_LOG=cluster=debug still shows a notice
// as one info line. The notice here is the cancel's countdown. The cluster
// component's info is enabled, though -q hides every other component's.
TEST(HiddenProgressTest, ANoticeIsTheClustersInfoLine) {
  auto settings =
      ParseLogSettings("cluster=debug", LogSettings(LogLevel::kError));
  ASSERT_TRUE(settings.has_value());
  ASSERT_TRUE(ConfigureLogging(*settings).has_value());
  const StderrCapture capture;
  ConfigureProgress(ProgressDisplay::kHidden);
  {
    ProgressPhase phase("Syncing scene", "prims", 2);
    phase.Add(2);
    static_cast<void>(phase.Finish());
  }
  base::diagnostic::SetProgressNotice("Ctrl-C again within 5 s to cancel");
  base::diagnostic::SetProgressNotice("Ctrl-C again within 4 s to cancel");
  base::diagnostic::SetProgressNotice({});
  EXPECT_EQ(capture.Text(), "Ctrl-C again within 5 s to cancel\n");
  ASSERT_TRUE(ConfigureLogging(LogSettings()).has_value());
}

// Points stderr at a pseudo-terminal of `columns` columns from its
// construction to its destruction. It reads what is drawn on the terminal.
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

  // Whether the terminal could be made. A container may have no
  // pseudo-terminals.
  [[nodiscard]] bool IsOpen() const { return terminal_ >= 0; }

  // Whether `text` is drawn within `deadline`. It reads what the terminal
  // received every 5 ms until the text shows.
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
  // A copy of stderr's earlier descriptor, to point stderr back at it.
  int saved_;
  // The terminal side, which stderr points at. It is negative until it
  // opens.
  int terminal_ = -1;
  // What the terminal received so far.
  std::string drawn_;
};

// On a terminal, a notice ends the line drawn in place, after " | ". It
// leaves when it is taken away, and is never a line of its own. The line is
// cut to the terminal's width before the notice, so the notice shows whole.
// Here 50 columns, less one kept free, leave 13 for the line. The other 36
// hold " | " and the notice.
TEST(ProgressOnATerminalTest, ANoticeEndsTheLineDrawnWhole) {
  StderrTerminal terminal(50);
  if (!terminal.IsOpen()) {
    GTEST_SKIP() << "no pseudo-terminal";
  }
  ConfigureProgress(ProgressDisplay::kShown);
  {
    ProgressPhase phase("Rendering a.exr", "passes", 64);
    phase.Add(8);
    base::diagnostic::SetProgressNotice("Ctrl-C again within 3 s to cancel");
    EXPECT_TRUE(terminal.HasDrawnWithin(
        "\rRendering a.e | Ctrl-C again within 3 s to cancel\x1b[K",
        kLineDeadline))
        << terminal.drawn();
    EXPECT_FALSE(
        terminal.drawn().contains("Ctrl-C again within 3 s to cancel\n"))
        << terminal.drawn();
    base::diagnostic::SetProgressNotice({});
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

// The seconds of the time left in the first match of `pattern`, whose first
// group is a time shown as "<n> s". It is -1 when nothing matches.
double ShownSeconds(const std::string& text, const std::regex& pattern) {
  std::smatch match;
  if (!std::regex_search(text, match, pattern)) {
    return -1.0;
  }
  const std::string digits = match.str(1);
  double seconds = -1.0;
  const auto [end, error] = std::from_chars(
      std::to_address(digits.begin()), std::to_address(digits.end()), seconds);
  return error == std::errc{} ? seconds : -1.0;
}

// The work of an earlier run counts in the percentage, and not in the rate.
// The phase starts with 90 of 100 units done, and shows no rate until it does
// some work itself. Then it does 1 unit in a time t, and 9 are left. So the
// time left is 9 t: 9 min for a t of 60 s. Here t is at least the 300 ms that
// the test sleeps, and at most the time since `before`.
TEST(ProgressOnATerminalTest, TheTimeLeftLeavesOutAnEarlierRunsWork) {
  StderrTerminal terminal(120);
  if (!terminal.IsOpen()) {
    GTEST_SKIP() << "no pseudo-terminal";
  }
  ConfigureProgress(ProgressDisplay::kShown);
  {
    const auto before = Clock::now();
    ProgressPhase phase("Rendering a.exr", "spp", 100, ProgressRate::kShown,
                        ProgressLine::kLater);
    phase.AddEarlier(90);
    phase.ShowLine();
    EXPECT_TRUE(terminal.HasDrawnWithin(
        "\rRendering a.exr:  90% (90/100 spp)\x1b[K", kLineDeadline))
        << terminal.drawn();
    std::this_thread::sleep_for(milliseconds{300});
    phase.Add(1);
    EXPECT_TRUE(terminal.HasDrawnWithin(
        "\rRendering a.exr:  91% (91/100 spp) | ", kLineDeadline))
        << terminal.drawn();
    const std::chrono::duration<double> most = Clock::now() - before;
    const double left =
        ShownSeconds(terminal.drawn(),
                     std::regex(R"(\(91/100 spp\) \| [^,]+, ETA ([0-9.]+) s)"));
    // The line rounds the time to hundredths of a second.
    EXPECT_GE(left, (9 * 0.3) - 0.01) << terminal.drawn();
    EXPECT_LE(left, (9 * most.count()) + 0.01) << terminal.drawn();
    static_cast<void>(phase.Finish());
  }
  ConfigureProgress(ProgressDisplay::kHidden);
}

// A machine whose disk reads 10 MB at each sample, taken every 100 ms. Its
// cgroup holds half of its memory.
base::machine::MachineSample BusyDisk() {
  static std::atomic<std::uint64_t> read{0};
  base::machine::MachineSample sample{.time = Clock::now(),
                                      .disk = {},
                                      .network_mounts = {},
                                      .cluster_link = {},
                                      .cpu = {},
                                      .memory = {},
                                      .devices = {},
                                      .host = {},
                                      .node_waits = {}};
  sample.disk = {
      .in = base::quantity::Bytes(read.fetch_add(10'000'000) + 10'000'000),
      .out = base::quantity::Bytes(0),
      .blocked = std::nullopt,
      .sampled_blocked = std::nullopt,
  };
  sample.memory = {
      .held = base::quantity::Bytes(500),
      .limit = base::quantity::Bytes(1000),
      .stalled = std::nullopt,
  };
  return sample;
}

// On a terminal, the CPU and memory line, then the IO line, follow the
// phase's line while the phase runs. The phase's last line erases them:
// the end clears down to the screen's end, after the cursor moves up to the
// phase's line. The terminal writes each newline as a return and a
// newline.
TEST(ProgressOnATerminalTest, TheMachinesLinesFollowThePhasesLineUntilItsEnd) {
  StderrTerminal terminal(120);
  if (!terminal.IsOpen()) {
    GTEST_SKIP() << "no pseudo-terminal";
  }
  ConfigureProgress(ProgressDisplay::kShown, &BusyDisk);
  {
    ProgressPhase phase("Loading stage", "layers", 4);
    phase.Add(1);
    EXPECT_TRUE(terminal.HasDrawnWithin(
        "Loading stage:  25% (1/4 layers)\x1b[K\r\n  ram 50%\x1b[K\r\n  "
        "disk ↓",
        kLineDeadline))
        << terminal.drawn();
    phase.Add(3);
    terminal.Forget();
    static_cast<void>(phase.Finish());
  }
  ConfigureProgress(ProgressDisplay::kHidden);
  EXPECT_TRUE(terminal.HasDrawnWithin(
      "\r\x1b[2ALoading stage: 100% (4/4 layers)", kLineDeadline))
      << terminal.drawn();
  EXPECT_TRUE(terminal.drawn().contains("done.\x1b[J\r\n")) << terminal.drawn();
}

// A machine with one render device, heard every 100 ms, that waits all the
// time.
base::machine::MachineSample WaitingDevice() {
  static std::atomic<std::int64_t> waited{0};
  base::machine::MachineSample sample = BusyDisk();
  sample.devices = {{
      .node = base::identity::HostName("render-01"),
      .render_node = base::identity::RenderNodeId{1},
      .named = {.device = "cpu0",
                .memory = base::machine::DeviceMemory::kRam,
                .figures = {.waited = std::chrono::nanoseconds(
                                waited.fetch_add(100'000'000) + 100'000'000),
                            .memory_used = std::nullopt,
                            .memory_total = std::nullopt,
                            .slowdown = std::nullopt,
                            .busy = std::nullopt,
                            .throttled = std::nullopt,
                            .others = std::nullopt}},
      .heard = sample.time,
      .before = std::nullopt,
  }};
  return sample;
}

// A machine of host render-01 whose one GPU device is half busy, with a
// quarter of its VRAM in use.
base::machine::MachineSample HalfBusyGpu() {
  base::machine::MachineSample sample = BusyDisk();
  sample.host = base::identity::HostName("render-01");
  sample.devices = {{
      .node = base::identity::HostName("render-01"),
      .render_node = base::identity::kNoRenderNode,
      .named = {.device = "gpu0",
                .memory = base::machine::DeviceMemory::kVram,
                .figures = {.waited = std::nullopt,
                            .memory_used = base::quantity::Bytes(25),
                            .memory_total = base::quantity::Bytes(100),
                            .slowdown = std::nullopt,
                            .busy = base::quantity::Fraction(0.5F),
                            .throttled = std::nullopt,
                            .others = std::nullopt}},
      .heard = sample.time,
      .before = std::nullopt,
  }};
  return sample;
}

// Any phase draws the GPU line, between the CPU and memory line and the IO
// line.
TEST(ProgressOnATerminalTest, TheGpuLineFollowsTheCpuAndMemoryLine) {
  StderrTerminal terminal(120);
  if (!terminal.IsOpen()) {
    GTEST_SKIP() << "no pseudo-terminal";
  }
  ConfigureProgress(ProgressDisplay::kShown, &HalfBusyGpu);
  {
    ProgressPhase phase("Loading stage", "layers", 4);
    phase.Add(1);
    EXPECT_TRUE(terminal.HasDrawnWithin(
        "\r\n  ram 50%\x1b[K\r\n  gpu 50% busy · vram 25%\x1b[K\r\n  disk ↓",
        kLineDeadline))
        << terminal.drawn();
    phase.Add(3);
    static_cast<void>(phase.Finish());
  }
  ConfigureProgress(ProgressDisplay::kHidden);
}

// Only a render phase draws the render devices' lines, after the machine's.
TEST(ProgressOnATerminalTest, ARenderPhaseDrawsTheDevicesLines) {
  StderrTerminal terminal(120);
  if (!terminal.IsOpen()) {
    GTEST_SKIP() << "no pseudo-terminal";
  }
  ConfigureProgress(ProgressDisplay::kShown, &WaitingDevice);
  {
    ProgressPhase loading("Loading stage", "layers", 4);
    loading.Add(1);
    EXPECT_TRUE(terminal.HasDrawnWithin("disk ↓", kLineDeadline))
        << terminal.drawn();
    EXPECT_FALSE(terminal.drawn().contains("render-01")) << terminal.drawn();
    loading.Add(3);
    static_cast<void>(loading.Finish());
  }
  {
    ProgressPhase rendering("Rendering cornell_box.exr", "spp", 4);
    rendering.Add(1);
    EXPECT_TRUE(
        terminal.HasDrawnWithin("\r\n  render-01 cpu0\x1b[K", kLineDeadline))
        << terminal.drawn();
    rendering.Add(3);
    static_cast<void>(rendering.Finish());
  }
  ConfigureProgress(ProgressDisplay::kHidden);
}

// A render device that waited all of the time since its heartbeat before.
base::machine::MachineSample StarvedDevice() {
  base::machine::MachineSample sample = WaitingDevice();
  base::machine::LiveDevice& device = sample.devices.front();
  device.before = base::machine::HeardWait{
      .waited = *device.named.figures.waited - milliseconds{100},
      .heard = device.heard - milliseconds{100},
  };
  return sample;
}

// On a terminal, a figure that holds the render back is drawn in reverse
// video, and only the figure.
TEST(ProgressOnATerminalTest, MarksTheFigureThatHoldsTheRenderBack) {
  StderrTerminal terminal(120);
  if (!terminal.IsOpen()) {
    GTEST_SKIP() << "no pseudo-terminal";
  }
  ConfigureProgress(ProgressDisplay::kShown, &StarvedDevice);
  {
    ProgressPhase rendering("Rendering cornell_box.exr", "spp", 4);
    rendering.Add(1);
    EXPECT_TRUE(terminal.HasDrawnWithin(
        "\r\n  render-01 cpu0 \x1b[7m100% waiting\x1b[27m\x1b[K",
        kLineDeadline))
        << terminal.drawn();
    rendering.Add(3);
    static_cast<void>(rendering.Finish());
  }
  ConfigureProgress(ProgressDisplay::kHidden);
}

// Off a terminal, a phase writes no machine line, whatever the machine
// reads.
TEST(ProgressOffATerminalTest, WritesNoMachineLine) {
  const StderrCapture capture;
  ConfigureProgress(ProgressDisplay::kShown, &BusyDisk);
  {
    ProgressPhase phase("Loading stage", "layers", 4);
    std::this_thread::sleep_for(milliseconds{350});
    phase.Add(4);
    static_cast<void>(phase.Finish());
  }
  ConfigureProgress(ProgressDisplay::kHidden);
  EXPECT_FALSE(capture.Text().contains("disk")) << capture.Text();
  EXPECT_FALSE(capture.Text().contains("ram")) << capture.Text();
}

}  // namespace
}  // namespace umbra::umbra
