// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra walks and writes a stack from a signal handler. See stack_trace.h
// for what a walk is, what a frame looks like, and what a handler may call.
//
// 1. Walk the stack into a fixed array, with LLVM libunwind's unw_* interface:
//    a. The walk starts from the registers that the signal interrupted, which
//       the handler receives in its ucontext_t.
//    b. A cursor, libunwind's place in a walk, is made where the handler runs
//       (unw_getcontext, unw_init_local). It gets the interrupted thread's
//       registers, the program counter last, and steps from there.
//    c. So the walk never steps through the handler's own frames, or through
//       the kernel's sigreturn trampoline, the bit of code that a handler
//       returns to. Stepping through the trampoline is not safe on arm64.
//       There, a function may sign its return address: it mixes in a code that
//       shows whether the address was changed. Whoever uses the address
//       authenticates it, which checks the code and removes it. At the
//       trampoline, the unwinder may take a stale answer to whether the frame
//       it lands on has signed.
//    d. The unwinder then authenticates a return address that was never signed.
//       That faults with SIGILL on a CPU with FEAT_FPAC, as the M2 and later
//       are. The fault kills the thread inside its own handler.
//    e. The first frame is the interrupted instruction. When its code, or a
//       caller's, has no call frame information, the unwinder cannot step out
//       of it. Its callers are then unknown.
// 2. Write each frame:
//    a. _dl_find_object gives its object and load bias, which is how far the
//       object lies in memory from the addresses in its file.
//    b. Abseil's symbolizer gives the name of the function around it, from the
//       object's symbol table, demangled.
//    c. The unwinder gives the function's start, from its call frame
//       information, for the offset in the function.
//    d. When the symbolizer finds no name, dladdr gives the exported symbol
//       around the frame, if any.
// 3. Write each object that a frame lies in, once, with its build ID. The build
//    ID comes from the NT_GNU_BUILD_ID note that the object's program headers
//    point at, in memory (System V gABI, "Program Header" and "Note Section").

#include "stack_trace.h"

// _dl_find_object and the ELF types are glibc's.
#include <dlfcn.h>
#include <elf.h>
#include <libunwind.h>
#include <link.h>
// _Unwind_FindEnclosingFunction is LLVM libunwind's.
#include <unwind.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): sigaction is POSIX's.
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string_view>

#include "absl/debugging/symbolize.h"
#include "umbra/base/core/build_info.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/version.h"

namespace umbra {
namespace {

// The digits of base 16, indexed by their value. The first ten are those of
// base 10.
constexpr std::string_view kHexDigits = "0123456789abcdef";

// The text the handlers cannot prepare themselves, prepared beforehand by
// PrepareStackTraces.
struct PreparedText {
  // The version text, "X.Y.Z (<build type>, <arch>)", and its length.
  std::array<char, 256> version{};
  std::size_t version_size = 0;
  // The program's path, and its length. The program's link map leaves its
  // path empty.
  std::array<char, 4096> program_path{};
  std::size_t program_path_size = 0;

  // See version.
  [[nodiscard]] std::string_view Version() const {
    return {version.data(), version_size};
  }
  // See program_path.
  [[nodiscard]] std::string_view ProgramPath() const {
    return {program_path.data(), program_path_size};
  }
};

// The prepared text. PrepareStackTraces writes it once, before any handler
// is installed. The handlers read it, since they reach nothing but globals.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
PreparedText prepared;

// One register a signal interrupted, as libunwind numbers it, with its
// value in the handler's context.
struct InterruptedRegister {
  // The register, as libunwind numbers it (UNW_X86_64_*, UNW_AARCH64_*).
  int number = 0;
  // The register's value when the signal interrupted the thread.
  unw_word_t value = 0;
};

// NOLINTBEGIN(misc-include-cleaner): glibc's <signal.h> declares
// ucontext_t, and its register indices, through internal headers.

#ifdef __x86_64__
// A register libunwind steps with: its number in libunwind, and its index
// in a ucontext_t's general registers.
struct RegisterIndex {
  // libunwind's number for the register (UNW_X86_64_*).
  int number = 0;
  // The register's index in uc_mcontext.gregs (REG_*).
  int index = 0;
};

// The general-purpose registers and the stack pointer. The program counter
// is left out, since MoveToInterrupted sets it last.
constexpr std::array kRegisterIndices = {
    RegisterIndex{.number = UNW_X86_64_RAX, .index = REG_RAX},
    RegisterIndex{.number = UNW_X86_64_RDX, .index = REG_RDX},
    RegisterIndex{.number = UNW_X86_64_RCX, .index = REG_RCX},
    RegisterIndex{.number = UNW_X86_64_RBX, .index = REG_RBX},
    RegisterIndex{.number = UNW_X86_64_RSI, .index = REG_RSI},
    RegisterIndex{.number = UNW_X86_64_RDI, .index = REG_RDI},
    RegisterIndex{.number = UNW_X86_64_RBP, .index = REG_RBP},
    RegisterIndex{.number = UNW_X86_64_RSP, .index = REG_RSP},
    RegisterIndex{.number = UNW_X86_64_R8, .index = REG_R8},
    RegisterIndex{.number = UNW_X86_64_R9, .index = REG_R9},
    RegisterIndex{.number = UNW_X86_64_R10, .index = REG_R10},
    RegisterIndex{.number = UNW_X86_64_R11, .index = REG_R11},
    RegisterIndex{.number = UNW_X86_64_R12, .index = REG_R12},
    RegisterIndex{.number = UNW_X86_64_R13, .index = REG_R13},
    RegisterIndex{.number = UNW_X86_64_R14, .index = REG_R14},
    RegisterIndex{.number = UNW_X86_64_R15, .index = REG_R15},
};

// The general-purpose registers and the stack pointer in `context`,
// numbered as libunwind numbers them.
auto InterruptedRegisters(const ucontext_t& context) {
  const std::span general(context.uc_mcontext.gregs);
  std::array<InterruptedRegister, kRegisterIndices.size()> registers{};
  std::ranges::transform(
      kRegisterIndices, registers.begin(), [general](RegisterIndex entry) {
        return InterruptedRegister{
            .number = entry.number,
            .value = static_cast<unw_word_t>(
                general.subspan(static_cast<std::size_t>(entry.index)).front()),
        };
      });
  return registers;
}
#elifdef __aarch64__
// The registers in `context`, numbered as libunwind numbers them:
// - the general-purpose registers x0 to x30, libunwind's 0 to 30;
// - the stack pointer, libunwind's 31;
// - the pointer-authentication state, cleared.
//
// The program counter is left out, since MoveToInterrupted sets it last.
// The pointer-authentication state starts cleared, as a frame's does on
// entry. The frame's call frame information sets it where the frame signed
// its return address.
auto InterruptedRegisters(const ucontext_t& context) {
  std::array<InterruptedRegister, 33> registers{};
  int number = 0;
  for (const auto value : std::span(context.uc_mcontext.regs)) {
    registers.at(static_cast<std::size_t>(number)) = InterruptedRegister{
        .number = number,
        .value = static_cast<unw_word_t>(value),
    };
    ++number;
  }
  registers.at(UNW_AARCH64_SP) = InterruptedRegister{
      .number = UNW_AARCH64_SP,
      .value = static_cast<unw_word_t>(context.uc_mcontext.sp),
  };
  registers.at(UNW_AARCH64_SP + 1) = InterruptedRegister{
      .number = UNW_AARCH64_RA_SIGN_STATE,
      .value = 0,
  };
  return registers;
}
#endif

// NOLINTEND(misc-include-cleaner)

// Moves `cursor` to the frame a signal interrupted at `context`. Sets the
// frame's registers, then its program counter plus one. Returns
// UNW_ESUCCESS, or libunwind's error.
//
// The extra byte matters. libunwind takes every program counter for a
// return address. So it applies only the call frame information of the
// instructions before it, the call's. For an interrupted instruction, the
// rules of the instruction itself hold. libunwind applies them at the next
// byte, still inside the instruction and so inside the function.
//
// Without the byte, take a frame interrupted just after its prologue saved
// and signed its return address. libunwind steps it with the rules from
// before the save. It reads from the wrong stack offset. On arm64, it also
// authenticates the return address with the wrong modifier, which faults.
int MoveToInterrupted(unw_cursor_t& cursor, const ucontext_t& context) {
  for (const InterruptedRegister& set : InterruptedRegisters(context)) {
    if (const int status = unw_set_reg(&cursor, set.number, set.value);
        status != UNW_ESUCCESS) {
      return status;
    }
  }
  return unw_set_reg(&cursor, UNW_REG_IP,
                     static_cast<unw_word_t>(ProgramCounter(context) + 1));
}

// Whether the unwinder has call frame information for the frame at
// `cursor`. Without that information, the unwinder cannot step to the
// frame's caller.
bool HasUnwindInfo(unw_cursor_t& cursor) {
  unw_proc_info_t info{};
  return unw_get_proc_info(&cursor, &info) == UNW_ESUCCESS && info.end_ip != 0;
}

// Walks the callers of the frame at `cursor`, the interrupted one, into
// `walk`. The walk holds that frame already. Sets how the walk ended.
void StepFrames(unw_cursor_t& cursor, Walk& walk) {
  // A first step that ends is the stack's end only when the frame has call
  // frame information. Without it, the callers are lost. At a later frame,
  // the outermost frames, _start and a thread's start, often lack it. So
  // there a step that ends is the stack's end. Only a failed step loses
  // the callers.
  if (unw_step(&cursor) <= 0) {
    walk.end = HasUnwindInfo(cursor) ? WalkEnd::kComplete : WalkEnd::kLost;
    return;
  }
  while (true) {
    unw_word_t address = 0;
    if (unw_get_reg(&cursor, UNW_REG_IP, &address) != UNW_ESUCCESS ||
        address == 0) {
      return;
    }
    if (walk.count == walk.frames.size()) {
      walk.end = WalkEnd::kCut;
      return;
    }
    walk.frames.at(walk.count) = Frame{
        .pc = static_cast<std::uintptr_t>(address),
        .kind = FrameKind::kReturn,
    };
    ++walk.count;
    if (const int stepped = unw_step(&cursor); stepped <= 0) {
      walk.end = stepped < 0 ? WalkEnd::kLost : WalkEnd::kComplete;
      return;
    }
  }
}

// The address that names a frame's code: the interrupted instruction
// itself, or the call one byte before a return address.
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

// The path of the object `map` describes. That is its name, or the
// program's own path, since the program's link map leaves its name empty.
std::string_view ObjectPath(const link_map& map) {
  const std::string_view name =
      map.l_name == nullptr ? std::string_view() : std::string_view(map.l_name);
  return name.empty() ? prepared.ProgramPath() : name;
}

// The name of a function, as the symbolizer writes it, terminated by a
// zero. Its 1 KiB matches the buffer Abseil demangles into, so every name
// Abseil demangles fits.
using FunctionName = std::array<char, 1024>;

// Writes into `name` the name of the function around `address`, demangled,
// and returns its length. The name comes from the symbol table of the
// function's object: .symtab, or .dynsym when the object has no .symtab.
// Returns 0 when there is no name, or when the name does not fit.
//
// Abseil leaves a name mangled when its demangled form does not fit
// Abseil's buffer. Abseil cuts a name that does not fit `name`, and fills
// `name`. So a name that fills `name` counts as no name. A name is never
// written cut.
std::size_t SymbolizeFunction(std::uintptr_t address, FunctionName& name) {
  if (!absl::Symbolize(std::bit_cast<const void*>(address), name.data(),
                       static_cast<int>(name.size()))) {
    return 0;
  }
  const std::size_t length =
      std::string_view(name.data(), name.size()).find('\0');
  return length < name.size() - 1 ? length : 0;
}

// The address where the function around `address` starts, from its call
// frame information. Returns 0 when the function has none, as with the
// kernels that ISPC compiles.
std::uintptr_t FunctionStart(std::uintptr_t address) {
  return std::bit_cast<std::uintptr_t>(
      _Unwind_FindEnclosingFunction(std::bit_cast<void*>(address)));
}

// Writes " <name>+<offset>" for `address` in the function `name` that
// starts at `start`. Writes " <name>" alone when the start is 0, or after
// `address`.
void AppendFunction(ReportText& text, std::string_view name,
                    std::uintptr_t start, std::uintptr_t address) {
  text.Append(" ");
  text.Append(name);
  if (start != 0 && start <= address) {
    text.Append("+");
    text.AppendHex(address - start);
  }
}

// Writes one frame: its number, its address, its object and offset, and
// the function it lies in, when its name is found.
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
  FunctionName name{};
  if (const std::size_t length = SymbolizeFunction(address, name);
      length != 0) {
    AppendFunction(text, std::string_view(name.data(), length),
                   FunctionStart(address), address);
  } else if (Dl_info symbol{};
             dladdr(std::bit_cast<void*>(address), &symbol) != 0 &&
             symbol.dli_sname != nullptr) {
    AppendFunction(text, symbol.dli_sname,
                   std::bit_cast<std::uintptr_t>(symbol.dli_saddr), address);
  }
  text.Append("\n");
}

// The `size` bytes mapped at `address` in this process. The caller vouches
// that the range is mapped.
std::span<const std::byte> MappedBytes(std::uintptr_t address,
                                       std::size_t size) {
  // SAFETY: the callers pass a loaded object's ELF header, program headers
  // or PT_NOTE segment. The loader maps each readable, and keeps it mapped
  // while the object is loaded.
  UMBRA_UNSAFE_BUFFER_BEGIN
  return {std::bit_cast<const std::byte*>(address), size};
  UMBRA_UNSAFE_BUFFER_END
}

// The ELF structure T at `offset` in `bytes`, or nullopt when it does not
// fit. It is copied out, since the bytes need not be aligned for T.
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
// when the header cannot be found. The header lies in one of two places:
// - For a shared object, the mapping that _dl_find_object reports starts
//   with the header.
// - For the program, that mapping is its code alone. The header lies at
//   the load bias, where a position-independent program maps its first
//   segment. umbra is such a program.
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
// description. The name and the description are each padded to four
// bytes.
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
// program headers point at. Empty when the object has none.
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

}  // namespace

void ReportText::Append(std::string_view text) {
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

void ReportText::AppendHex(std::uintptr_t value) {
  Append("0x");
  AppendDigits(value, 16);
}

void ReportText::AppendDecimal(std::size_t value) { AppendDigits(value, 10); }

void ReportText::AppendTwoDigits(std::size_t value) {
  if (value < 10) {
    Append("0");
  }
  AppendDigits(value, 10);
}

void ReportText::AppendBytes(std::span<const std::byte> bytes) {
  for (const std::byte byte : bytes) {
    const auto value = std::to_integer<std::size_t>(byte);
    const std::array pair = {
        kHexDigits.at(value / 16),
        kHexDigits.at(value % 16),
    };
    Append(std::string_view(pair.data(), pair.size()));
  }
}

void ReportText::AppendDigits(std::uintmax_t value, std::uintmax_t base) {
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

void ReportText::Flush() {
  std::string_view text(chars_.data(), size_);
  size_ = 0;
  while (!text.empty()) {
    // NOLINTNEXTLINE(misc-include-cleaner): <unistd.h> declares ssize_t.
    const ssize_t written = write(output_, text.data(), text.size());
    // A write interrupted before any byte is retried. Any other failure
    // ends the flush, since nothing is left to report it to.
    if (written < 0 && errno == EINTR) {
      continue;
    }
    if (written <= 0) {
      return;
    }
    text.remove_prefix(static_cast<std::size_t>(written));
  }
}

void ObjectList::Add(const Walk& walk) {
  for (const Frame& frame : walk.Reported()) {
    const auto object = FindObject(LookupAddress(frame));
    const auto seen = std::span(objects_).first(count_);
    if (!object.has_value() || count_ == objects_.size() ||
        std::ranges::contains(seen, object->dlfo_link_map,
                              &dl_find_object::dlfo_link_map)) {
      continue;
    }
    objects_.at(count_) = *object;
    ++count_;
  }
}

void ObjectList::Write(ReportText& text) const {
  text.Append("objects:\n");
  for (const dl_find_object& object : std::span(objects_).first(count_)) {
    text.Append("  ");
    text.Append(ObjectPath(*object.dlfo_link_map));
    if (const auto build_id = BuildId(object); !build_id.empty()) {
      text.Append(" build ID ");
      text.AppendBytes(build_id);
    }
    text.Append("\n");
  }
}

// NOLINTBEGIN(misc-include-cleaner): glibc's <signal.h> and <unistd.h>
// declare ucontext_t and ssize_t through internal headers.

void PrepareStackTraces() {
  const base::core::BuildInfo build = base::core::GetBuildInfo();
  auto& version = prepared.version;
  const auto formatted =
      std::format_to_n(version.data(), version.size(), "{} ({}, {})",
                       base::core::Version(), build.build_type, build.arch);
  prepared.version_size =
      std::min(static_cast<std::size_t>(formatted.size), version.size());
  auto& path = prepared.program_path;
  const ssize_t length = readlink("/proc/self/exe", path.data(), path.size());
  prepared.program_path_size =
      length > 0 ? static_cast<std::size_t>(length) : 0;
  // The symbolizer copies the program's path for when /proc/self/exe
  // cannot open. readlink leaves `path` unterminated, so it is passed only
  // when a zero fits after it. The first lookup maps the symbolizer's
  // arena, reads its object map and fills its cache. It runs here, not in
  // a handler.
  const bool terminated = prepared.program_path_size != 0 &&
                          prepared.program_path_size < path.size();
  if (terminated) {
    path.at(prepared.program_path_size) = '\0';
  }
  absl::InitializeSymbolizer(terminated ? path.data() : nullptr);
  FunctionName name{};
  static_cast<void>(SymbolizeFunction(
      std::bit_cast<std::uintptr_t>(&PrepareStackTraces), name));
  unw_context_t registers{};
  unw_cursor_t cursor{};
  unw_getcontext(&registers);
  unw_init_local(&cursor, &registers);
  while (unw_step(&cursor) > 0) {
  }
}

std::string_view VersionText() { return prepared.Version(); }

std::uintptr_t ProgramCounter(const ucontext_t& context) {
#ifdef __x86_64__
  return static_cast<std::uintptr_t>(context.uc_mcontext.gregs[REG_RIP]);
#elifdef __aarch64__
  return static_cast<std::uintptr_t>(context.uc_mcontext.pc);
#endif
}

void RaiseDefault(int signal) {
  struct sigaction action {};
  action.sa_handler = SIG_DFL;
  sigemptyset(&action.sa_mask);
  sigaction(signal, &action, nullptr);
  // A failed raise leaves nothing to do, since the handler returns either
  // way.
  static_cast<void>(raise(signal));
}

// NOLINTEND(misc-include-cleaner)

void WalkStack(Walk& walk, const ucontext_t& context) {
  walk = Walk{};
  walk.frames.at(0) = Frame{
      .pc = ProgramCounter(context),
      .kind = FrameKind::kInterrupted,
  };
  walk.count = 1;
  unw_context_t registers{};
  unw_cursor_t cursor{};
  unw_getcontext(&registers);
  if (unw_init_local(&cursor, &registers) != UNW_ESUCCESS ||
      MoveToInterrupted(cursor, context) != UNW_ESUCCESS) {
    walk.end = WalkEnd::kLost;
    return;
  }
  StepFrames(cursor, walk);
}

void WriteFrames(ReportText& text, const Walk& walk) {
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
}

}  // namespace umbra
