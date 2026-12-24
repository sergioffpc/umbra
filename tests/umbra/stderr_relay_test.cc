// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the relay of another process's stderr (apps/umbra/stderr_relay.h). The
// other process writes into a pipe, and its text arrives in chunks that may end
// in the middle of a line. The tests check that:
// - a stream of bytes is cut into whole lines, wherever its chunks end;
// - bytes with no newline yet wait for it, and end the stream as a last
//   line;
// - the relay writes on stderr the whole lines that a pipe carries, and the
//   last line when the pipe ends or the relay finishes.
// A test of the relay writes into a pipe of its own, in place of the other
// process. It reads stderr back from a file in memory (stderr_capture.h).

#include "stderr_relay.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <string_view>

#include "stderr_capture.h"

namespace umbra::umbra {
namespace {

using ::umbra::diagnostics::StderrRelay;
using ::umbra::diagnostics::WholeLines;

// How long a test waits for the relay's thread to write a line.
constexpr std::chrono::seconds kRelayWait{30};

// A pipe as a forked process and its parent hold it. The test writes into
// it as the child does, and hands its read end to the relay.
class Pipe {
 public:
  Pipe() {
    std::array<int, 2> ends{};
    EXPECT_EQ(pipe2(ends.data(), O_CLOEXEC), 0);
    read_ = ends.at(0);
    write_ = ends.at(1);
  }
  Pipe(const Pipe&) = delete;
  Pipe& operator=(const Pipe&) = delete;
  Pipe(Pipe&&) = delete;
  Pipe& operator=(Pipe&&) = delete;
  ~Pipe() { CloseWriteEnd(); }

  // The read end, which the relay takes and closes.
  [[nodiscard]] int read_end() const { return read_; }

  // Writes `bytes` into the pipe, in one write.
  void Write(std::string_view bytes) const {
    EXPECT_EQ(write(write_, bytes.data(), bytes.size()),
              static_cast<ssize_t>(bytes.size()));
  }

  // Closes the write end, as a process that ends does. The pipe then ends.
  void CloseWriteEnd() {
    if (write_ >= 0) {
      close(write_);
      write_ = -1;
    }
  }

 private:
  // The read end. The relay under test closes it.
  int read_ = -1;
  // The write end, or -1 once it is closed.
  int write_ = -1;
};

// A chunk of two whole lines gives both, with their newlines.
TEST(WholeLines, GivesTheLinesAChunkCompletes) {
  WholeLines lines;

  EXPECT_EQ(lines.Take("joined\nrendering\n"), "joined\nrendering\n");
}

// A line that a chunk leaves open is given once a later chunk ends it, and
// not before.
TEST(WholeLines, HoldsTheBytesWithNoNewlineUntilItComes) {
  WholeLines lines;

  EXPECT_EQ(lines.Take("joined\nrend"), "joined\n");
  EXPECT_EQ(lines.Take("er"), "");
  EXPECT_EQ(lines.Take("ing\nwrote"), "rendering\n");
}

// A stream may end in the middle of a line. TakeLast gives those bytes a
// newline, and gives them once.
TEST(WholeLines, EndsTheStreamWithTheBytesHeldAsALastLine) {
  WholeLines lines;
  ASSERT_EQ(lines.Take("joined\nfatal: out of mem"), "joined\n");

  EXPECT_EQ(lines.TakeLast(), "fatal: out of mem\n");
  EXPECT_EQ(lines.TakeLast(), "");
}

// A stream that ends with a newline has no last line to add.
TEST(WholeLines, AddsNoLineToAStreamThatEndsWithANewline) {
  WholeLines lines;
  ASSERT_EQ(lines.Take("joined\n"), "joined\n");

  EXPECT_EQ(lines.TakeLast(), "");
}

// What the other process writes comes out on stderr, whole and in order.
TEST(StderrRelay, WritesTheLinesThePipeCarries) {
  const StderrCapture capture;
  Pipe pipe;
  StderrRelay relay(pipe.read_end());

  pipe.Write("Render node 1 joined the run\n");
  pipe.Write("warning: slow disk\n");
  pipe.CloseWriteEnd();
  relay.Finish();

  EXPECT_EQ(capture.Text(),
            "Render node 1 joined the run\nwarning: slow disk\n");
}

// The relay writes a line while the pipe stays open, and holds the bytes
// after it until their newline comes.
TEST(StderrRelay, HoldsALineUntilItsNewline) {
  const StderrCapture capture;
  Pipe pipe;
  StderrRelay relay(pipe.read_end());

  pipe.Write("joined\nrend");
  ASSERT_TRUE(capture.HasWrittenWithin("joined\n", kRelayWait));
  EXPECT_EQ(capture.Text(), "joined\n");
  pipe.Write("ering\n");

  EXPECT_TRUE(capture.HasWrittenWithin("joined\nrendering\n", kRelayWait));
}

// A process that dies in the middle of a line still shows it: the pipe's
// end makes a line of the bytes left.
TEST(StderrRelay, WritesTheBytesLeftAsALastLineWhenThePipeEnds) {
  const StderrCapture capture;
  Pipe pipe;
  const StderrRelay relay(pipe.read_end());

  pipe.Write("fatal: out of mem");
  pipe.CloseWriteEnd();

  EXPECT_TRUE(capture.HasWrittenWithin("fatal: out of mem\n", kRelayWait));
}

// Finish does not wait for a pipe that some process still holds open. It
// writes what the pipe holds, the bytes with no newline too.
TEST(StderrRelay, FinishesWhileAWriterStillHoldsThePipe) {
  const StderrCapture capture;
  Pipe pipe;
  StderrRelay relay(pipe.read_end());

  pipe.Write("the run ended\nleft");
  relay.Finish();

  EXPECT_EQ(capture.Text(), "the run ended\nleft\n");
}

}  // namespace
}  // namespace umbra::umbra
