// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The relay of another process's stderr onto this process's stderr.
//
// The problem. A process that shows its progress on a terminal draws it again
// and again on the last lines, and has to know where the cursor is
// (stderr_output.h). A second process that writes there moves the cursor. The
// first one then draws its next lines in the wrong place.
//
// The solution. Only the first process writes on the terminal. The stderr of
// the second one is a pipe, a channel that one process writes into and another
// reads from. The first process reads the pipe, and writes each line above its
// own progress line, as it writes its own diagnostics:
//
//   the second process ── pipe ──▶ relay ─┐
//                                         ├─▶ writer ──▶ terminal
//          the first process's own lines ─┘
//
// `umbra render` relays the stderr of the render node it forks, when it draws
// its progress on a terminal (apps/umbra/commands/render.h).
//
// Whole lines. A read of the pipe may end in the middle of a line. If the relay
// wrote the half line, the progress line would be drawn right after it. So it
// writes whole lines only:
//
// - Bytes with no newline yet wait for their newline.
// - When the relay ends, the bytes left are written as a last line.
//
// The pipe ends once every process that holds its write end has closed it or
// ended.

#pragma once

#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::diagnostics {

// Cuts a stream of bytes into whole lines, as the bytes arrive in chunks of
// any size.
class WholeLines {
 public:
  // Takes `chunk`, the next bytes of the stream. Returns the lines that the
  // chunk completes, each with its newline, in the stream's order. Holds
  // the bytes after the last newline for the next chunk.
  [[nodiscard]] std::string Take(std::string_view chunk);

  // Returns the bytes held as the stream's last line, ended with a newline,
  // and holds nothing more. Returns nothing when no byte is held.
  [[nodiscard]] std::string TakeLast();

 private:
  // The bytes after the stream's last newline.
  std::string held_;
};

// Relays a pipe onto stderr from a thread of its own, named "stderr-relay".
class StderrRelay {
 public:
  // Starts to relay `pipe`, the read end of a pipe. The relay owns it, and
  // Finish closes it.
  explicit StderrRelay(int pipe);
  StderrRelay(const StderrRelay&) = delete;
  StderrRelay& operator=(const StderrRelay&) = delete;
  StderrRelay(StderrRelay&&) = delete;
  StderrRelay& operator=(StderrRelay&&) = delete;
  // Finishes the relay.
  ~StderrRelay();

  // Writes what the pipe still holds, ends the relay and closes the pipe. It
  // does not wait for the pipe to end. So call it once the writing process has
  // ended: everything that process wrote is then in the pipe. A process that
  // still holds the write end does not keep Finish waiting. A second call does
  // nothing.
  void Finish();

 private:
  // The thread's body. Relays the pipe until it ends, or until `stop` is
  // requested and the pipe is empty. Then writes the last line.
  void Run(const std::stop_token& stop) const;

  // The read end of the pipe.
  int pipe_;
  // The relaying thread. It starts last, once the pipe is set.
  std::jthread thread_;
};

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
