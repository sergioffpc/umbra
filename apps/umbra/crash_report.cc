// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the crash report is written; what a report holds, see
// crash_report.h.
//
// A signal handler runs at any point of the interrupted code, which may
// hold a lock or be inside malloc, so the report uses only calls that are
// safe there (signal-safety(7)): it formats into a fixed buffer and
// write(2)s it, walks the stack with LLVM's libunwind, which reads the
// call frame information of every object and so walks through code built
// without frame pointers, and finds each frame's object with glibc's
// _dl_find_object, which is lock-free for that very use. What allocates
// or loads lazily (the version text, the unwinder's first walk) is done
// when the report is installed. Only dladdr, for the symbol names, is
// outside the POSIX list: glibc takes the loader's lock there, which a
// dlopen in progress in another thread may hold, so a watchdog bounds the
// report: SIGALRM, ten seconds after it starts, ends the process with the
// fatal signal whether the report is done or not.
//
// Installing it:
//
// 1. Format the version line into a fixed buffer and read the program's
//    path from /proc/self/exe, which the handler cannot do.
// 2. Walk the stack once, so that the unwinder has found its tables before
//    the first crash needs them.
// 3. Give the calling thread its alternate stack
//    (include/umbra/core/signal_stack.h), and install the handler
//    on each fatal signal with SA_ONSTACK, to run on that stack, and every
//    fatal signal blocked while it runs, so that a fault inside it is
//    delivered with nothing to catch it: the kernel ends the process with
//    the default action instead of entering the handler again.
//
// On a fatal signal, in the handler:
//
// 1. Claim the report with an atomic flag; a thread that finds it claimed
//    waits for the first report to end the process, for two seconds at
//    most, and then dies of its own signal. Start the watchdog.
// 2. Write the signal, its reason, the fault address and the program
//    counter, then the version line. The report starts with a newline,
//    which ends a progress line drawn in place.
// 3. Walk the stack with _Unwind_Backtrace into a fixed array. The walk
//    starts in the handler: its own frames and the kernel's sigreturn
//    trampoline come first, and the frame that the signal interrupted is
//    the one the unwinder marks as a signal frame (_Unwind_GetIPInfo), the
//    first one written. When the interrupted code has no call frame
//    information, the unwinder ends the walk without reaching it: the
//    report then writes that frame alone, from the program counter in the
//    signal's context, and says its callers are unknown.
// 4. Write each frame: _dl_find_object gives its object and load bias, and
//    dladdr the exported symbol around it.
// 5. Write each object that a frame lies in, once, with its build ID, read
//    from the NT_GNU_BUILD_ID note that its program headers point at, in
//    memory (System V gABI, "Program Header" and "Note Section").
// 6. Restore the signal's default action and raise it again: delivered as
//    the handler returns, it dumps core and ends the process as it would
//    have without the report.

#include "crash_report.h"

// sigaction, sigaltstack and the SA_ flags are POSIX's, which <csignal>
// does not declare; _dl_find_object and the ELF types are glibc's.
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): nanosleep is POSIX's.
#include <time.h>
#include <unistd.h>
#include <unwind.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>

#include "umbra/core/build_info.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/core/signal_stack.h"
#include "umbra/core/version.h"

namespace umbra {
namespace {

// The signals that end umbra with a report: an invalid memory access, an
// illegal instruction, a bus error, an arithmetic error and abort().
constexpr std::array kFatalSignals = {
    SIGSEGV, SIGILL, SIGBUS, SIGFPE, SIGABRT,
};

// The frames the report walks and writes, at most: a stack overflow has
// thousands, all the same.
constexpr std::size_t kMaxFrames = 64;

// How long a second crashing thread waits for the first report, in steps
// of 10 ms: two seconds.
constexpr int kWaitSteps = 200;

// How long a report may take before its watchdog ends the process anyway,
// in seconds: dladdr may wait for a dlopen in another thread.
constexpr unsigned kWatchdogSeconds = 10;

// Indexed by a digit's value, in base 10 or 16.
constexpr std::string_view kHexDigits = "0123456789abcdef";

// The text the handler cannot prepare itself, prepared at install time.
struct PreparedText {
  // "umbra version X.Y.Z (<build type>, <arch>)", as the start block of a
  // render shows it, and its length.
  std::array<char, 256> version_line{};
  std::size_t version_line_size = 0;
  // The program's path, which its link map leaves empty, and its length.
  std::array<char, 4096> program_path{};
  std::size_t program_path_size = 0;

  // See version_line.
  [[nodiscard]] std::string_view VersionLine() const {
    return {version_line.data(), version_line_size};
  }
  // See program_path.
  [[nodiscard]] std::string_view ProgramPath() const {
    return {program_path.data(), program_path_size};
  }
};

// Written once at install time, read by the handler, which reaches nothing
// but globals.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
PreparedText prepared;

// Set by the first thread that reports.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
std::atomic<bool> reporting{false};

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
  void Append(std::string_view text) {
    while (!text.empty()) {
      const std::size_t count = std::min(text.size(), chars_.size() - size_);
      std::ranges::copy(text.substr(0, count),
                        std::span(chars_).subspan(size_).begin());
      size_ += count;
      text.remove_prefix(count);
      if (size_ == chars_.size()) {
        Flush();
      }
    }
  }

  // Appends `value` in hexadecimal, with "0x" and no leading zeros.
  void AppendHex(std::uintptr_t value) {
    Append("0x");
    AppendDigits(value, 16);
  }

  // Appends `value` in decimal.
  void AppendDecimal(std::size_t value) { AppendDigits(value, 10); }

  // Appends `bytes` as two hexadecimal digits each.
  void AppendBytes(std::span<const std::byte> bytes) {
    for (const std::byte byte : bytes) {
      const auto value = std::to_integer<std::size_t>(byte);
      const std::array pair = {
          kHexDigits.at(value / 16),
          kHexDigits.at(value % 16),
      };
      Append(std::string_view(pair.data(), pair.size()));
    }
  }

 private:
  // Appends the digits of `value` in `base`, 10 or 16, most significant
  // first.
  void AppendDigits(std::uintmax_t value, std::uintmax_t base) {
    std::array<char, 2 * sizeof(value)> digits{};
    std::size_t first = digits.size();
    while (true) {
      --first;
      digits.at(first) = kHexDigits.at(value % base);
      value /= base;
      if (value == 0) {
        break;
      }
    }
    Append(std::string_view(digits.data(), digits.size()).substr(first));
  }

  // Writes the buffer to stderr and empties it.
  void Flush() {
    std::string_view text(chars_.data(), size_);
    size_ = 0;
    while (!text.empty()) {
      // NOLINTNEXTLINE(misc-include-cleaner): <unistd.h> declares ssize_t.
      const ssize_t written = write(STDERR_FILENO, text.data(), text.size());
      // Retried when interrupted before writing anything; given up on
      // otherwise, since there is nowhere left to report it.
      if (written < 0 && errno == EINTR) {
        continue;
      }
      if (written <= 0) {
        return;
      }
      text.remove_prefix(static_cast<std::size_t>(written));
    }
  }

  std::array<char, 1024> chars_{};
  std::size_t size_ = 0;
};

// The name of a fatal signal.
std::string_view SignalName(int signal) {
  switch (signal) {
    case SIGSEGV:
      return "SIGSEGV";
    case SIGILL:
      return "SIGILL";
    case SIGBUS:
      return "SIGBUS";
    case SIGFPE:
      return "SIGFPE";
    default:
      return "SIGABRT";
  }
}

// Why a signal was sent, when a process sent it, from its si_code, or empty
// when the kernel sent it for a fault (signal(7)).
std::string_view SenderReason(int code) {
  switch (code) {
    case SI_USER:
      return "sent by kill";
    case SI_TKILL:
      return "sent by tkill or raise";
    case SI_QUEUE:
      return "sent by sigqueue";
    case SI_KERNEL:
      return "sent by the kernel";
    default:
      return {};
  }
}

// Why the kernel sent SIGSEGV, from its si_code.
std::string_view SegvReason(int code) {
  switch (code) {
    case SEGV_MAPERR:
      return "address not mapped to object";
    case SEGV_ACCERR:
      return "invalid permissions for mapped object";
    default:
      return "invalid memory access";
  }
}

// Why the kernel sent SIGBUS, from its si_code.
std::string_view BusReason(int code) {
  switch (code) {
    case BUS_ADRALN:
      return "invalid address alignment";
    case BUS_ADRERR:
      return "nonexistent physical address";
    case BUS_OBJERR:
      return "object-specific hardware error";
    default:
      return "bus error";
  }
}

// Why the kernel sent SIGILL, from its si_code.
std::string_view IllReason(int code) {
  switch (code) {
    case ILL_ILLOPC:
      return "illegal opcode";
    case ILL_ILLOPN:
      return "illegal operand";
    case ILL_PRVOPC:
      return "privileged opcode";
    default:
      return "illegal instruction";
  }
}

// Why the kernel sent SIGFPE, from its si_code.
std::string_view FpeReason(int code) {
  switch (code) {
    case FPE_INTDIV:
      return "integer divide by zero";
    case FPE_INTOVF:
      return "integer overflow";
    case FPE_FLTDIV:
      return "floating-point divide by zero";
    default:
      return "arithmetic error";
  }
}

// Why `signal` was sent, from its si_code.
std::string_view Reason(int signal, int code) {
  if (const std::string_view sender = SenderReason(code); !sender.empty()) {
    return sender;
  }
  switch (signal) {
    case SIGSEGV:
      return SegvReason(code);
    case SIGBUS:
      return BusReason(code);
    case SIGILL:
      return IllReason(code);
    case SIGFPE:
      return FpeReason(code);
    default:
      return "abort";
  }
}

// glibc's <signal.h> and <unistd.h> declare siginfo_t, ucontext_t, stack_t
// and ssize_t through internal headers.
// NOLINTBEGIN(misc-include-cleaner): see above.

// The program counter where the signal stopped the thread.
std::uintptr_t ProgramCounter(const ucontext_t& context) {
#ifdef __x86_64__
  return static_cast<std::uintptr_t>(context.uc_mcontext.gregs[REG_RIP]);
#elifdef __aarch64__
  return static_cast<std::uintptr_t>(context.uc_mcontext.pc);
#endif
}

// The first lines: the signal, its reason, the addresses and the version.
void WriteHeader(ReportText& text, int signal, const siginfo_t& info,
                 const ucontext_t& context) {
  text.Append("\numbra crashed: ");
  text.Append(SignalName(signal));
  text.Append(": ");
  text.Append(Reason(signal, info.si_code));
  // A signal a process sent (si_code SI_USER, SI_TKILL, SI_QUEUE: zero or
  // below) has no fault address; its sender's process ID takes its place.
  if (info.si_code <= 0) {
    text.Append("\n  sent by process ");
    text.AppendDecimal(static_cast<std::size_t>(info.si_pid));
  } else {
    text.Append("\n  fault address ");
    text.AppendHex(std::bit_cast<std::uintptr_t>(info.si_addr));
  }
  text.Append(", pc ");
  text.AppendHex(ProgramCounter(context));
  text.Append("\n");
  text.Append(prepared.VersionLine());
  text.Append("\n");
}

// NOLINTEND(misc-include-cleaner)

// What a frame's program counter is.
enum class FrameKind : std::uint8_t {
  // The return address of a call still running.
  kReturn,
  // The address of the instruction the signal interrupted.
  kInterrupted,
};

// One frame of the walk: its program counter, and what that is.
struct Frame {
  std::uintptr_t pc = 0;
  FrameKind kind = FrameKind::kReturn;
};

// How a walk ended.
enum class WalkEnd : std::uint8_t {
  // At the end of the stack.
  kComplete,
  // At kMaxFrames, before the end of the stack.
  kCut,
  // Before the interrupted frame: the unwinder stepped out of the
  // handler but not into the code the signal interrupted, as when that
  // code has no call frame information. Its callers are unknown.
  kLost,
};

// The frames of a walk, filled by CollectFrame: the first `count` of
// `frames`, how the walk ended, and the index of the interrupted frame.
struct Walk {
  std::array<Frame, kMaxFrames> frames{};
  std::size_t count = 0;
  WalkEnd end = WalkEnd::kComplete;
  std::size_t interrupted = 0;

  // The frames from the interrupted one on.
  [[nodiscard]] std::span<const Frame> Reported() const {
    return std::span(frames).subspan(interrupted, count - interrupted);
  }
};

// The unwinder's callback: records the frame of `context` into the Walk at
// `walk`.
_Unwind_Reason_Code CollectFrame(_Unwind_Context* context, void* walk) {
  auto& frames = *static_cast<Walk*>(walk);
  if (frames.count == frames.frames.size()) {
    frames.end = WalkEnd::kCut;
    return _URC_END_OF_STACK;
  }
  int before = 0;
  const std::uintptr_t address = _Unwind_GetIPInfo(context, &before);
  if (address == 0) {
    return _URC_END_OF_STACK;
  }
  frames.frames.at(frames.count) = Frame{
      .pc = address,
      .kind = before != 0 ? FrameKind::kInterrupted : FrameKind::kReturn,
  };
  ++frames.count;
  return _URC_NO_REASON;
}

// Walks the calling thread's stack into `walk`, for a signal that stopped
// the thread at `interrupted_pc`. The frames before the interrupted one are
// the handler's and the kernel's, and are never reported. The interrupted
// frame is `interrupted_pc` whether or not the unwinder reaches it: the
// unwinder hands a frame over only once it has found how to step out of it,
// so in code without call frame information it ends the walk at the
// sigreturn trampoline, and the interrupted frame stands alone.
void WalkStack(Walk& walk, std::uintptr_t interrupted_pc) {
  walk = Walk{};
  _Unwind_Backtrace(CollectFrame, &walk);
  const auto frames = std::span(walk.frames).first(walk.count);
  const auto interrupted =
      std::ranges::find(frames, FrameKind::kInterrupted, &Frame::kind);
  if (interrupted == frames.end()) {
    walk.count = 1;
    walk.end = WalkEnd::kLost;
    walk.interrupted = 0;
  } else {
    walk.interrupted = static_cast<std::size_t>(interrupted - frames.begin());
  }
  walk.frames.at(walk.interrupted) =
      Frame{.pc = interrupted_pc, .kind = FrameKind::kInterrupted};
}

// The address that names a frame's code: the interrupted instruction
// itself, or the call before a return address.
std::uintptr_t LookupAddress(const Frame& frame) {
  return frame.kind == FrameKind::kInterrupted ? frame.pc : frame.pc - 1;
}

// The object that `address` lies in, or nullopt when it lies in none.
std::optional<dl_find_object> FindObject(std::uintptr_t address) {
  dl_find_object object{};
  if (_dl_find_object(std::bit_cast<void*>(address), &object) != 0 ||
      object.dlfo_link_map == nullptr) {
    return std::nullopt;
  }
  return object;
}

// The path of the object `map` describes: its name, or the program's own
// path, which the program's link map leaves empty.
std::string_view ObjectPath(const link_map& map) {
  const std::string_view name =
      map.l_name == nullptr ? std::string_view() : std::string_view(map.l_name);
  return name.empty() ? prepared.ProgramPath() : name;
}

// Writes one frame: its address, its object and offset, and the exported
// symbol it lies in, if any.
void WriteFrame(ReportText& text, std::size_t number, const Frame& frame) {
  const std::uintptr_t address = LookupAddress(frame);
  text.Append("  #");
  text.AppendDecimal(number);
  text.Append(" ");
  text.AppendHex(address);
  if (const auto object = FindObject(address); object.has_value()) {
    text.Append(" (");
    text.Append(ObjectPath(*object->dlfo_link_map));
    text.Append("+");
    text.AppendHex(address - object->dlfo_link_map->l_addr);
    text.Append(")");
  }
  Dl_info symbol{};
  if (dladdr(std::bit_cast<void*>(address), &symbol) != 0 &&
      symbol.dli_sname != nullptr) {
    text.Append(" ");
    text.Append(symbol.dli_sname);
    text.Append("+");
    text.AppendHex(address - std::bit_cast<std::uintptr_t>(symbol.dli_saddr));
  }
  text.Append("\n");
}

// The `size` bytes mapped at `address` in this process.
std::span<const std::byte> MappedBytes(std::uintptr_t address,
                                       std::size_t size) {
  // SAFETY: the callers pass a range of a loaded object, its ELF header,
  // its program headers or a PT_NOTE segment, which the loader mapped
  // readable and keeps mapped while the object is loaded.
  UMBRA_UNSAFE_BUFFER_BEGIN
  return {std::bit_cast<const std::byte*>(address), size};
  UMBRA_UNSAFE_BUFFER_END
}

// The ELF structure T at `offset` in `bytes`, or nullopt when it does not
// fit; copied out, since the bytes need not be aligned for T.
template <typename T>
std::optional<T> ReadAt(std::span<const std::byte> bytes, std::size_t offset) {
  if (offset > bytes.size() || bytes.size() - offset < sizeof(T)) {
    return std::nullopt;
  }
  std::array<std::byte, sizeof(T)> copy{};
  std::ranges::copy(bytes.subspan(offset, sizeof(T)), copy.begin());
  return std::bit_cast<T>(copy);
}

// Whether `bytes` are the characters of `text`.
bool EqualsText(std::span<const std::byte> bytes, std::string_view text) {
  return std::ranges::equal(
      bytes, text, {}, [](std::byte byte) { return static_cast<char>(byte); });
}

// The address of the ELF header of the object `object` describes, or 0
// when it cannot be found. For a shared object, the mapping that
// _dl_find_object reports starts with it; for the program, that mapping is
// its code alone, and the header lies at the load bias, where a
// position-independent program, as umbra is, maps its first segment.
std::uintptr_t ElfHeaderAddress(const dl_find_object& object) {
  constexpr std::string_view kMagic(ELFMAG, SELFMAG);
  const auto start = std::bit_cast<std::uintptr_t>(object.dlfo_map_start);
  if (EqualsText(MappedBytes(start, kMagic.size()), kMagic)) {
    return start;
  }
  const std::uintptr_t bias = object.dlfo_link_map->l_addr;
  return bias != 0 && EqualsText(MappedBytes(bias, kMagic.size()), kMagic)
             ? bias
             : 0;
}

// The description of the NT_GNU_BUILD_ID note among `notes`, or empty when
// they hold none. Each note is a header, its owner's name and its
// description, each padded to four bytes.
std::span<const std::byte> FindBuildId(std::span<const std::byte> notes) {
  constexpr std::string_view kGnu("GNU\0", 4);
  const auto padded = [](std::size_t size) { return (size + 3) & ~3UZ; };
  std::size_t offset = 0;
  while (const auto note = ReadAt<ElfW(Nhdr)>(notes, offset)) {
    const std::size_t name = offset + sizeof(ElfW(Nhdr));
    const std::size_t description = name + padded(note->n_namesz);
    if (description + note->n_descsz > notes.size()) {
      return {};
    }
    if (note->n_type == NT_GNU_BUILD_ID &&
        EqualsText(notes.subspan(name, note->n_namesz), kGnu)) {
      return notes.subspan(description, note->n_descsz);
    }
    offset = description + padded(note->n_descsz);
  }
  return {};
}

// The build ID of the object `object` describes, from the notes its
// program headers point at, or empty when it has none.
std::span<const std::byte> BuildId(const dl_find_object& object) {
  const std::uintptr_t address = ElfHeaderAddress(object);
  if (address == 0) {
    return {};
  }
  const auto header =
      ReadAt<ElfW(Ehdr)>(MappedBytes(address, sizeof(ElfW(Ehdr))), 0);
  if (!header.has_value()) {
    return {};
  }
  const auto programs = MappedBytes(address + header->e_phoff,
                                    header->e_phnum * sizeof(ElfW(Phdr)));
  for (std::size_t index = 0; index < header->e_phnum; ++index) {
    const auto program =
        ReadAt<ElfW(Phdr)>(programs, index * sizeof(ElfW(Phdr)));
    if (!program.has_value() || program->p_type != PT_NOTE) {
      continue;
    }
    const auto notes = MappedBytes(
        object.dlfo_link_map->l_addr + program->p_vaddr, program->p_memsz);
    if (const auto build_id = FindBuildId(notes); !build_id.empty()) {
      return build_id;
    }
  }
  return {};
}

// Writes each object that a frame of `walk` lies in, once, with its build
// ID when it has one.
void WriteObjects(ReportText& text, const Walk& walk) {
  std::array<const link_map*, kMaxFrames> written{};
  std::size_t count = 0;
  text.Append("objects:\n");
  for (const Frame& frame : walk.Reported()) {
    const auto object = FindObject(LookupAddress(frame));
    const auto seen = std::span(written).first(count);
    if (!object.has_value() ||
        std::ranges::find(seen, object->dlfo_link_map) != seen.end()) {
      continue;
    }
    written.at(count) = object->dlfo_link_map;
    ++count;
    text.Append("  ");
    text.Append(ObjectPath(*object->dlfo_link_map));
    if (const auto build_id = BuildId(*object); !build_id.empty()) {
      text.Append(" build ID ");
      text.AppendBytes(build_id);
    }
    text.Append("\n");
  }
}

// NOLINTBEGIN(misc-include-cleaner): see ProgramCounter.

// Writes the report of `signal` on stderr.
void WriteReport(int signal, const siginfo_t& info, const ucontext_t& context) {
  // Static: the alternate stack is small, and only one thread reports.
  static Walk walk;
  ReportText text;
  WriteHeader(text, signal, info, context);
  WalkStack(walk, ProgramCounter(context));
  text.Append("stack, innermost first:\n");
  std::size_t number = 0;
  for (const Frame& frame : walk.Reported()) {
    WriteFrame(text, number, frame);
    ++number;
  }
  switch (walk.end) {
    case WalkEnd::kComplete:
      break;
    case WalkEnd::kCut:
      text.Append("  ... (more frames not shown)\n");
      break;
    case WalkEnd::kLost:
      text.Append(
          "  ... (callers unknown: the unwinder found no call frame "
          "information for this frame)\n");
      break;
  }
  WriteObjects(text, walk);
}

// Restores the default action of `signal` and raises it, to be delivered
// once the handler returns and unblocks it.
void RaiseDefault(int signal) {
  struct sigaction action{};
  action.sa_handler = SIG_DFL;
  sigemptyset(&action.sa_mask);
  sigaction(signal, &action, nullptr);
  // Nothing is left to do if it fails: the handler returns either way.
  static_cast<void>(raise(signal));
}

// The fatal signal being reported, for the watchdog.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
std::atomic<int> reported_signal{0};

// The watchdog's handler: ends the process with the reported signal, on
// whichever thread SIGALRM reaches.
void EndReport(int /*alarm*/) {
  RaiseDefault(reported_signal.load(std::memory_order_acquire));
}

// Has SIGALRM end the process with `signal` in kWatchdogSeconds, should the
// report not have ended it by then.
void StartWatchdog(int signal) {
  reported_signal.store(signal, std::memory_order_release);
  struct sigaction action{};
  action.sa_handler = EndReport;
  sigemptyset(&action.sa_mask);
  sigaction(SIGALRM, &action, nullptr);
  alarm(kWatchdogSeconds);
}

// Waits up to two seconds for the reporting thread to end the process.
void WaitForReport() {
  const timespec step{.tv_sec = 0, .tv_nsec = 10'000'000};
  for (int waited = 0; waited < kWaitSteps; ++waited) {
    nanosleep(&step, nullptr);
  }
}

// The handler of every fatal signal, with sigaction's signature.
// NOLINTNEXTLINE(misc-const-correctness): sa_sigaction's signature.
void Report(int signal, siginfo_t* info, void* context) {
  const int saved_errno = errno;
  if (reporting.exchange(true, std::memory_order_acq_rel)) {
    WaitForReport();
  } else {
    StartWatchdog(signal);
    WriteReport(signal, *info, *static_cast<const ucontext_t*>(context));
  }
  RaiseDefault(signal);
  errno = saved_errno;
}

// Formats the version line and reads the program's path.
void PrepareText() {
  const core::BuildInfo build = core::GetBuildInfo();
  auto& line = prepared.version_line;
  const auto formatted =
      std::format_to_n(line.data(), line.size(), "umbra version {} ({}, {})",
                       core::Version(), build.build_type, build.arch);
  prepared.version_line_size =
      std::min(static_cast<std::size_t>(formatted.size), line.size());
  auto& path = prepared.program_path;
  const ssize_t length = readlink("/proc/self/exe", path.data(), path.size());
  prepared.program_path_size =
      length > 0 ? static_cast<std::size_t>(length) : 0;
}

// NOLINTEND(misc-include-cleaner)

// Walks the stack once, so that the unwinder finds its tables now.
void PrepareUnwinder() {
  Walk walk;
  _Unwind_Backtrace(CollectFrame, &walk);
}

}  // namespace

std::expected<void, core::Error> InstallCrashReport() {
  PrepareText();
  PrepareUnwinder();
  core::ConfigureThreadSignalStack();
  struct sigaction action{};
  action.sa_sigaction = Report;
  action.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigemptyset(&action.sa_mask);
  for (const int signal : kFatalSignals) {
    sigaddset(&action.sa_mask, signal);
  }
  for (const int signal : kFatalSignals) {
    if (sigaction(signal, &action, nullptr) != 0) {
      return std::unexpected(
          core::Error(core::ErrorCode::kUnavailable,
                      std::format("cannot install the crash report: {}",
                                  std::generic_category().message(errno))));
    }
  }
  return {};
}

}  // namespace umbra
