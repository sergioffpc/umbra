// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra relays another process's stderr. See apps/umbra/stderr_relay.h for
// what the relay writes.
//
// The relay's thread waits on the pipe with poll(2), then reads what the pipe
// holds. Each chunk it reads may complete lines. The thread writes them with
// one write, above the progress line (stderr_output.h).
//
// The thread ends in one of two ways:
//
// - The pipe ends. Every process that held the write end has closed it or
//   ended, and a read returns no byte.
// - Finish asks it to stop. The thread then reads until the pipe is empty,
//   without waiting. It does not wait for the pipe's end, because a process may
//   still hold the write end, such as one that the writing process started. The
//   thread waits on the pipe at most 50 ms at a time, so it soon sees the
//   request.
//
// Either way, the thread then writes the bytes left as a last line.

#include "stderr_relay.h"

#include <sys/poll.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "stderr_output.h"
#include "umbra/base/thread/thread_setup.h"

namespace umbra::diagnostics {
namespace {

// How long the relay's thread waits on the pipe before it looks for a
// request to stop.
constexpr std::chrono::milliseconds kWait{50};

// The most bytes the thread reads at once: the default capacity of a pipe
// on Linux (pipe(7)).
constexpr std::size_t kChunkBytes = 65536;

// Whether `pipe` holds bytes or has ended, within `patience`. A read then
// returns at once. A wait that fails answers yes too: the read then fails
// as well, and ends the relay.
bool IsReadableWithin(int pipe, std::chrono::milliseconds patience) {
  pollfd waited{.fd = pipe, .events = POLLIN, .revents = 0};
  while (true) {
    const int ready = poll(&waited, 1, static_cast<int>(patience.count()));
    // A wait that a signal interrupts starts again.
    if (ready < 0 && errno == EINTR) {
      continue;
    }
    return ready != 0;
  }
}

// Whether `pipe` holds bytes or has ended, before `stop` is requested and
// the pipe is found empty. The request is read before each wait. Once
// Finish asks, the pipe holds everything its writer wrote. So the relay
// then reads on without waiting, and an empty pipe ends it.
bool CanReadBeforeStop(int pipe, const std::stop_token& stop) {
  while (true) {
    const bool finishing = stop.stop_requested();
    if (IsReadableWithin(pipe,
                         finishing ? std::chrono::milliseconds(0) : kWait)) {
      return true;
    }
    if (finishing) {
      return false;
    }
  }
}

// Writes `lines` above the progress line, unless there are none.
void WriteLines(std::string_view lines) {
  if (!lines.empty()) {
    WriteAboveProgressLine(lines);
  }
}

}  // namespace

std::string WholeLines::Take(std::string_view chunk) {
  const std::size_t newline = chunk.rfind('\n');
  if (newline == std::string_view::npos) {
    held_.append(chunk);
    return {};
  }
  std::string lines =
      std::exchange(held_, std::string(chunk.substr(newline + 1)));
  lines.append(chunk.substr(0, newline + 1));
  return lines;
}

std::string WholeLines::TakeLast() {
  if (held_.empty()) {
    return {};
  }
  return std::exchange(held_, std::string()) + "\n";
}

StderrRelay::StderrRelay(int pipe)
    : pipe_(pipe),
      thread_([this](const std::stop_token& stop) { Run(stop); }) {}

StderrRelay::~StderrRelay() { Finish(); }

void StderrRelay::Finish() {
  if (!thread_.joinable()) {
    return;
  }
  thread_.request_stop();
  thread_.join();
  close(pipe_);
}

void StderrRelay::Run(const std::stop_token& stop) const {
  // umbra owns this thread, so it sets the state every thread runs with.
  base::thread::ConfigureThread("stderr-relay");
  WholeLines lines;
  std::array<char, kChunkBytes> chunk{};
  while (CanReadBeforeStop(pipe_, stop)) {
    const auto size = read(pipe_, chunk.data(), chunk.size());
    if (size < 0 && errno == EINTR) {
      continue;
    }
    // No byte is the pipe's end. An error ends the relay too.
    if (size <= 0) {
      break;
    }
    WriteLines(lines.Take(std::string_view(chunk.data(), chunk.size())
                              .substr(0, static_cast<std::size_t>(size))));
  }
  WriteLines(lines.TakeLast());
}

}  // namespace umbra::diagnostics
