// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stack of a thread, walked and written from inside a signal handler.
// The crash report (crash_report.h) and the thread stacks (thread_stacks.h)
// share this code. So both write their frames and objects the same way, and
// CONTRIBUTING.md's symbolizing command reads both.
//
// A frame reads as follows:
//
//   #2 0xaaaab8c312e7 (/opt/umbra/bin/umbra+0x3c12e7) umbra::Render()+0x24
//
// The parts of a frame:
// - its number, innermost first;
// - its address;
// - the object it lies in, with the offset in that object's own addresses;
// - the function it lies in, demangled, with the frame's offset in it.
//
// Abseil's symbolizer reads the function's name from the object's symbol
// table (docs/adr/0034-stack-reports-name-their-functions.md). Both of
// umbra's builds keep that table, though umbra's symbols are hidden. A
// stripped dependency has no symbol table. Its name is then the exported
// symbol around the frame, if any. The demangler leaves out the parameters
// and the template arguments, as "<>".
//
// llvm-symbolizer turns the offsets into a file and line. It finds the
// matching debug info by each object's build ID. The list of objects at the
// end of a report gives those IDs:
//
//   objects:
//     /opt/umbra/lib/libkernels.so
//     /opt/umbra/bin/umbra build ID 9e04...
//
// umbra's binaries carry a build ID (cmake/UmbraCompiler.cmake). An object
// built without one, as the dependencies are, is listed without one.
//
// Every frame but the first is a call still running. Its address is one
// byte before its return address, so it names the line of the call. The
// first frame is always the instruction where the signal stopped the
// thread. Some code has no call frame information, such as the kernels
// ISPC compiles. The unwinder cannot step out of such a frame. The stack is
// then that frame alone, with its callers unknown.
//
// Everything here is safe in a signal handler (signal-safety(7)), except
// three calls:
// - dladdr takes the loader's lock.
// - Abseil's symbolizer allocates from an arena of its own, over mmap,
//   never with malloc. It holds the arena's lock with every signal blocked.
//   So a handler never waits on the thread it interrupted. The ADR above
//   holds the evidence.
// - LLVM's libunwind caches the call frame information it has found,
//   behind a read-write lock. It may take the loader's lock to find an
//   object's call frame information.
//
// A thread may hold one of these locks when the signal interrupts it, inside
// dlopen or while it unwinds an exception. The report then waits for that
// thread. Each caller bounds that wait, as its own file says.
//
// The rest is safe:
// - The text is formatted into fixed buffers, and written with write(2).
// - LLVM's libunwind walks the stack from the registers the signal
//   interrupted (stack_trace.cc says why). It reads the call frame
//   information of every object. So it walks through code built without
//   frame pointers.
// - glibc's _dl_find_object finds each frame's object. It is lock-free for
//   that very use.
//
// PrepareStackTraces does beforehand what allocates or loads lazily: the
// version text, the symbolizer's first lookup and the unwinder's first walk.

#pragma once

// dl_find_object is glibc's, and ucontext_t is POSIX's.
#include <dlfcn.h>
#include <ucontext.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// The most frames a walk holds. A stack overflow has thousands, all the
// same.
inline constexpr std::size_t kMaxFrames = 64;

// The text of a report, collected in a fixed buffer. The buffer is written
// to the report's output when full and at the end. So a report is a few
// writes, not one per field.
class ReportText {
 public:
  // Writes the report to the file descriptor `output`.
  explicit ReportText(int output) : output_(output) {}
  ReportText(const ReportText&) = delete;
  ReportText& operator=(const ReportText&) = delete;
  ReportText(ReportText&&) = delete;
  ReportText& operator=(ReportText&&) = delete;
  ~ReportText() { Flush(); }

  // Appends `text`, and writes the buffer out whenever it fills.
  void Append(std::string_view text);

  // Appends `value` in hexadecimal, with "0x" and no leading zeros.
  void AppendHex(std::uintptr_t value);

  // Appends `value` in decimal.
  void AppendDecimal(std::size_t value);

  // Appends `value` in decimal, padded with zeros to two digits.
  void AppendTwoDigits(std::size_t value);

  // Appends `bytes` as two lowercase hexadecimal digits each.
  void AppendBytes(std::span<const std::byte> bytes);

 private:
  // Appends the digits of `value` in `base`, 10 or 16, most significant
  // first.
  void AppendDigits(std::uintmax_t value, std::uintmax_t base);

  // Writes the buffer to the output and empties it.
  void Flush();

  // The file descriptor the report is written to.
  int output_;
  // The text not yet written. Only the first `size_` characters hold
  // text.
  std::array<char, 1024> chars_{};
  // How many of `chars_` hold text.
  std::size_t size_ = 0;
};

// What a frame's program counter is.
enum class FrameKind : std::uint8_t {
  // The return address of a call still running.
  kReturn,
  // The address of the instruction the signal interrupted.
  kInterrupted,
};

// One frame of a walk: its program counter, and what that is.
struct Frame {
  // The program counter: an interrupted instruction or a return address.
  std::uintptr_t pc = 0;
  // Which of the two kinds `pc` is.
  FrameKind kind = FrameKind::kReturn;
};

// How a walk ended.
enum class WalkEnd : std::uint8_t {
  // At the end of the stack.
  kComplete,
  // At kMaxFrames, before the end of the stack.
  kCut,
  // At a frame whose code has no call frame information. The unwinder
  // cannot step out of that frame, so its callers are unknown.
  kLost,
};

// The frames of a walk, filled by WalkStack: the first `count` of
// `frames`, the interrupted one first, and how the walk ended.
struct Walk {
  // The frames, innermost first. Only the first `count` are walked.
  std::array<Frame, kMaxFrames> frames{};
  // How many of `frames` the walk filled.
  std::size_t count = 0;
  // Why the walk stopped.
  WalkEnd end = WalkEnd::kComplete;

  // The frames walked, which a report writes.
  [[nodiscard]] std::span<const Frame> Reported() const {
    return std::span(frames).first(count);
  }
};

// The objects that the frames of one or more walks lie in. Each object is
// listed once, in the order first seen, up to kMaxObjects.
class ObjectList {
 public:
  // Adds the objects of the reported frames of `walk` not listed yet. Drops
  // them once the list is full.
  void Add(const Walk& walk);

  // Writes "objects:" and each object listed, with its build ID when it
  // has one.
  void Write(ReportText& text) const;

 private:
  // The most objects listed. umbra and its dependencies are fewer.
  static constexpr std::size_t kMaxObjects = 128;

  // The objects listed, in the order first seen. Only the first `count_`
  // hold an object.
  std::array<dl_find_object, kMaxObjects> objects_{};
  // How many of `objects_` are listed.
  std::size_t count_ = 0;
};

// Prepares what writing a stack needs and a signal handler cannot do. It
// runs outside any handler, and prepares these:
// - the version text;
// - the program's path;
// - the symbolizer, given that path, which looks up one name;
// - the unwinder's tables, found by walking the calling thread's stack once.
//
// Each report's installer calls it. Calling it again is harmless.
void PrepareStackTraces();

// The version, build type and CPU, as in "0.1.0 (Debug, x86-64-v3)". The
// start block of a render shows the same text. Empty until
// PrepareStackTraces runs.
std::string_view VersionText();

// The program counter where a signal stopped the thread, from the context
// its handler received.
std::uintptr_t ProgramCounter(const ucontext_t& context);

// Walks the calling thread's stack into `walk`, from inside the handler of
// a signal that interrupted the thread at `context`. The walk goes from the
// interrupted frame outwards, never through the handler's own frames.
void WalkStack(Walk& walk, const ucontext_t& context);

// Writes the reported frames of `walk`, one per line, indented by two
// spaces. A walk that did not reach the end of the stack gets one more
// line, which says how it ended.
void WriteFrames(ReportText& text, const Walk& walk);

// Restores the default action of `signal` and raises it on the calling
// thread, from inside the signal's handler. The kernel delivers the signal
// once the handler returns and unblocks it. The signal then ends the
// process as it would have without the handler. It dumps core when its
// default action does.
void RaiseDefault(int signal);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
