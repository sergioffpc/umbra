// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stack of a thread, walked and written from inside a signal handler:
// what the crash report (crash_report.h) and the thread stacks
// (thread_stacks.h) share, so that both write their frames and objects the
// same way and CONTRIBUTING.md's symbolizing command reads both.
//
// A frame is written as
//
//   #2 0xaaaab8c312e7 (/opt/umbra/bin/umbra+0x3c12e7) umbra::Render()+0x24
//
// its number, innermost first; its address; the object it lies in, with
// the offset in that object's own addresses; and the function it lies in,
// demangled, with the frame's offset in it. Abseil's symbolizer reads the
// name from the object's symbol table
// (docs/adr/0034-stack-reports-name-their-functions.md), which both of
// umbra's builds keep, though umbra's symbols are hidden; for a stripped
// dependency, which has none, it is the exported symbol around the frame,
// if any. The demangler leaves out the parameters and the template
// arguments, "<>". The offsets in the objects are what llvm-symbolizer
// reads, with each object's build ID, which the list of objects at the end
// of a report gives, to find the matching debug info, for the file and
// line:
//
//   objects:
//     /opt/umbra/lib/libkernels.so
//     /opt/umbra/bin/umbra build ID 9e04...
//
// umbra's binaries carry a build ID (cmake/UmbraCompiler.cmake); an object
// built without one, as the dependencies are, is listed without. Every frame
// but the first is the call that is still running, one byte before its
// return address, so that it names the line of the call. The first frame is
// always the instruction the signal stopped the thread at; when that code
// has no call frame information, as kernels compiled by ISPC lack, the
// unwinder cannot step out of it, and the stack is that frame alone, with
// its callers unknown.
//
// Everything here is safe in a signal handler (signal-safety(7)) but three.
// dladdr takes the loader's lock. Abseil's symbolizer allocates from an
// arena of its own, over mmap, never with malloc, and holds the arena's
// lock with every signal blocked, so that a handler never waits on the
// thread it interrupted (the ADR above says how this was checked). LLVM's
// libunwind keeps a cache of the call frame information it has found,
// behind a read-write lock, and may take the loader's lock to find an
// object's. A thread interrupted while it held either of these, inside
// dlopen or while it unwound for an exception, makes the report wait for
// it; how each caller bounds that wait is in its own file. The rest formats
// into fixed buffers and write(2)s them, walks the stack with LLVM's
// libunwind, which reads the call frame information of every object and so
// walks through code built without frame pointers, from the registers the
// signal interrupted (stack_trace.cc says why), and finds each frame's
// object with glibc's _dl_find_object, which is lock-free for that very
// use. What allocates or loads lazily (the version text, the symbolizer's
// first lookup, the unwinder's first walk) is done beforehand, by
// PrepareStackTraces.

#ifndef UMBRA_APPS_UMBRA_STACK_TRACE_H_
#define UMBRA_APPS_UMBRA_STACK_TRACE_H_

// dl_find_object is glibc's, ucontext_t POSIX's.
#include <dlfcn.h>
#include <ucontext.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// The frames a walk holds, at most: a stack overflow has thousands, all
// the same.
inline constexpr std::size_t kMaxFrames = 64;

// The text of a report, collected in a fixed buffer and written to stderr
// when full and at the end, so that a report is a few writes, not one per
// field.
class ReportText {
 public:
  ReportText() = default;
  ReportText(const ReportText&) = delete;
  ReportText& operator=(const ReportText&) = delete;
  ReportText(ReportText&&) = delete;
  ReportText& operator=(ReportText&&) = delete;
  ~ReportText() { Flush(); }

  // Appends `text`, writing the buffer out whenever it fills.
  void Append(std::string_view text);

  // Appends `value` in hexadecimal, with "0x" and no leading zeros.
  void AppendHex(std::uintptr_t value);

  // Appends `value` in decimal.
  void AppendDecimal(std::size_t value);

  // Appends `value` in decimal, padded with zeros to two digits.
  void AppendTwoDigits(std::size_t value);

  // Appends `bytes` as two hexadecimal digits each.
  void AppendBytes(std::span<const std::byte> bytes);

 private:
  // Appends the digits of `value` in `base`, 10 or 16, most significant
  // first.
  void AppendDigits(std::uintmax_t value, std::uintmax_t base);

  // Writes the buffer to stderr and empties it.
  void Flush();

  // The text not yet written; only the first `size_` characters are.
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
  // Which of the two `pc` is.
  FrameKind kind = FrameKind::kReturn;
};

// How a walk ended.
enum class WalkEnd : std::uint8_t {
  // At the end of the stack.
  kComplete,
  // At kMaxFrames, before the end of the stack.
  kCut,
  // At a frame whose code has no call frame information, which the
  // unwinder cannot step out of: its callers are unknown.
  kLost,
};

// The frames of a walk, filled by WalkStack: the first `count` of
// `frames`, the interrupted one first, and how the walk ended.
struct Walk {
  // The frames, innermost first; only the first `count` are walked.
  std::array<Frame, kMaxFrames> frames{};
  // How many of `frames` the walk filled.
  std::size_t count = 0;
  // Why the walk stopped.
  WalkEnd end = WalkEnd::kComplete;

  // The frames walked: those a report writes.
  [[nodiscard]] std::span<const Frame> Reported() const {
    return std::span(frames).first(count);
  }
};

// The objects that the frames of one or more walks lie in, each once, in
// the order first seen, up to a fixed number.
class ObjectList {
 public:
  // Adds the objects of the reported frames of `walk` not listed yet.
  void Add(const Walk& walk);

  // Writes "objects:" and each object listed, with its build ID when it
  // has one.
  void Write(ReportText& text) const;

 private:
  // The objects listed, at most: umbra and its dependencies are fewer.
  static constexpr std::size_t kMaxObjects = 128;

  // The objects listed, in the order first seen; only the first `count_`.
  std::array<dl_find_object, kMaxObjects> objects_{};
  // How many of `objects_` are listed.
  std::size_t count_ = 0;
};

// Prepares, outside any signal handler, what writing a stack needs and
// cannot do in one: the version text, the program's path, the
// symbolizer, given that path and made to look up one name, and the
// unwinder's tables, found by walking the calling thread's stack once.
// Called by each report's installer; calling it again is harmless.
void PrepareStackTraces();

// The version, build type and CPU, "0.1.0 (Debug, apple-m2)", as the
// start block of a render shows them; empty until PrepareStackTraces.
std::string_view VersionText();

// The program counter where a signal stopped the thread, from the context
// its handler received.
std::uintptr_t ProgramCounter(const ucontext_t& context);

// Walks the calling thread's stack into `walk`, from inside the handler of
// a signal that interrupted the thread at `context`: from the interrupted
// frame outwards, never through the handler's own frames.
void WalkStack(Walk& walk, const ucontext_t& context);

// Writes the reported frames of `walk`, one per line, indented by two
// spaces, and a line that says how the walk ended when it did not reach
// the end of the stack.
void WriteFrames(ReportText& text, const Walk& walk);

// Restores the default action of `signal` and raises it on the calling
// thread, from inside the signal's handler: delivered once the handler
// returns and unblocks it, it ends the process as it would have without
// the handler, with a core dump when the signal's default action makes
// one.
void RaiseDefault(int signal);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_STACK_TRACE_H_
