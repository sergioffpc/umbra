// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stack of a thread, read and written out from inside a signal handler. The
// crash report (crash_report.h) and the thread stacks (thread_stacks.h) share
// this code, so their stacks read the same. This file owns how a stack is
// walked, and what signal-safe code is.
//
// What a stack tells. A thread's stack holds one piece of memory for each call
// that the thread is in. include/umbra/base/thread/signal_stack.h says what a
// stack is, and what a signal handler is. Such a piece is a frame. It also
// keeps the return address: the place in the caller where the thread goes on
// once the call returns. So the return addresses, from the newest call to the
// oldest, say how the thread came to be where it is. To read them one after
// another is to walk the stack. Here main calls Render, Render calls Trace, and
// a signal stops the thread inside Trace:
//
//          the stack             what the walk finds, from the bottom up
//   ┌───────────────────────┐
//   │ frame of main         │    #2 main, where it calls Render
//   │ frame of Render       │    #1 Render, where it calls Trace
//   │ frame of Trace        │    #0 Trace, where the signal stopped it
//   └───────────────────────┘
//
// How a walk steps. Nothing in the stack itself says where a frame ends, or
// where in it the return address lies. The compiler knows, and writes it beside
// the code, as call frame information. For each instruction, it says how to
// find the caller's frame. A library, LLVM's libunwind, reads it. The walk
// starts from the registers that the thread had when the signal stopped it, and
// goes out one frame at a time.
//
// Some code has no call frame information, such as the kernels that ISPC
// compiles. The unwinder cannot step out of such a frame. If the signal stopped
// the thread there, the stack is that frame alone, with its callers unknown.
//
// A frame as text. A frame reads as follows:
//
//   #2 0xaaaab8c312e7 (/opt/umbra/bin/umbra+0x3c12e7) umbra::Render()+0x24
//
// It has four parts:
//
// - its number, innermost first;
// - its address;
// - the object it lies in, with the offset in that object's own addresses. An
//   object is a file of code that the process has loaded: the program, or a
//   shared library;
// - the function it lies in, with the frame's offset in it.
//
// The address of frame 0 is the instruction where the signal stopped the
// thread. Every other frame is a call still running. Its address is one byte
// before its return address, so it lies in the call itself. The return address
// could already belong to the next line of the source.
//
// Names. Abseil's symbolizer finds the function's name in the symbol table of
// the object, a list of its functions and their addresses
// (docs/adr/0034-stack-reports-name-their-functions.md). Both of umbra's builds
// keep that table. A dependency may be stripped of it. The name is then that of
// the exported symbol around the frame, if there is one. In C++, a compiled
// name also spells out the types, in a code of its own. The symbolizer turns it
// back into the name of the source, without the parameters, and with "<>" for
// the template arguments.
//
// Files and lines. llvm-symbolizer turns the offsets into a file and a line, as
// CONTRIBUTING.md shows. It needs the debug info of the very build that ran. A
// build ID is a number that the linker gives each build of an object. The
// objects at the end of a report give theirs:
//
//   objects:
//     /opt/umbra/lib/libkernels.so
//     /opt/umbra/bin/umbra build ID 9e04...
//
// umbra's binaries carry a build ID (cmake/UmbraCompiler.cmake). An object
// built without one is listed without one.
//
// Signal-safe code. A signal stops a thread in the middle of anything. Say that
// the thread is allocating memory, and holds the allocator's lock:
//
//   the thread    malloc takes its lock ─▶ stopped by the signal
//   the handler                             calls malloc ─▶ waits for the lock
//
// The thread lets go of the lock only once it runs again. It runs again only
// once the handler returns. The handler never returns, since it waits for the
// lock. The thread hangs for good. So a handler may only run signal-safe code:
// code that neither allocates memory nor takes a lock. signal-safety(7) lists
// the functions of the system that a handler may call.
//
// The code here keeps to that rule in these ways:
//
// - It puts the text together in buffers of a fixed size, and writes them with
//   write(2).
// - It finds each frame's object with glibc's _dl_find_object, which takes no
//   lock.
// - PrepareStackTraces does beforehand what allocates or loads something the
//   first time: the version text, the symbolizer's first lookup and the
//   unwinder's first walk.
//
// Three calls break the rule:
//
// - dladdr takes the lock of the loader, the part of the system that loads
//   objects.
// - Abseil's symbolizer allocates, from memory of its own and never with
//   malloc. It holds the lock of that memory with every signal blocked. So a
//   handler never waits there for the thread it stopped. The ADR above holds
//   the evidence.
// - LLVM's libunwind keeps the call frame information that it has found, behind
//   a read-write lock. It may take the loader's lock to find an object's call
//   frame information.
//
// A thread may hold one of these locks when a signal stops it, inside dlopen or
// while it unwinds an exception. A report may then have to wait.
// crash_report.cc and thread_stacks.cc say how each report bounds that wait,
// and where it does not.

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
// thread. If the thread does not block the signal, the process ends inside
// this call. In the signal's own handler, the signal is blocked, and the kernel
// delivers it once the handler returns and unblocks it. The signal then ends
// the process as it would have without the handler. It dumps core when its
// default action does.
void RaiseDefault(int signal);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
