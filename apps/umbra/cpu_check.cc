// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the CPU check of cpu_check.h runs.
//
// The check has to run before any code that may use an instruction the CPU
// lacks. Three things make that so:
//
// - When it runs. A program's file may hold a list of functions called
//   .preinit_array. The dynamic loader, the part of the system that brings a
//   program and its libraries into memory, calls them first. The initializers
//   of the libraries and of umbra, which build their global variables, come
//   after.
// - How it is compiled. This file alone is compiled for the instructions that
//   every CPU of the target has: x86-64 or generic Armv8-A
//   (UMBRA_ARCH_BASELINE in cmake/UmbraCompiler.cmake). It is not sanitized
//   either. The code that a sanitizer adds needs the sanitizer's own runtime,
//   which may not have started.
// - What it calls. It calls only functions that keep to those instructions too:
//   the CPU detection of compiler-rt or libc, libc's write and _exit, and
//   libc's memmove, which libc picks for the CPU it runs on.
//
// In sanitizer builds, the sanitizer runtime's own .preinit_array entry may
// run first.
//
// 1. The loader calls CheckCpu, the function that kPreinitCheckCpu points to,
//    with main's arguments.
// 2. On amd64, a program can ask the CPU what it has, with the instruction
//    CPUID. CheckCpu has compiler-rt ask, and keep the answers in a table. Then
//    it asks the table whether the CPU has every feature of x86-64-v3.
// 3. On arm64, only the kernel may ask the CPU itself. It tells each process
//    what it found, in the auxiliary vector: a short list of facts that the
//    process gets as it starts. CheckCpu reads two entries of it with
//    getauxval, AT_HWCAP and AT_HWCAP2. Each bit of them stands for one
//    feature. CpuCheckMessage looks for each feature of UMBRA_ARCH that the
//    compiler may use in a program.
// 4. When a feature is missing, CheckCpu writes one fatal line to stderr, and
//    exits with 1. It runs no destructors or atexit handlers, since none exist
//    yet. On arm64 the line names the missing features.
//
// Sources:
// - The Linux kernel, "ARM64 ELF hwcaps",
//   Documentation/arch/arm64/elf_hwcaps.rst: the HWCAP bits, and the ID
//   register fields each one reports.
// - Arm, "Arm Architecture Reference Manual for A-profile architecture",
//   DDI 0487: the features of Armv8.2-A and the extensions before it.

#include "cpu_check.h"

#include <unistd.h>

#include <string_view>

#ifdef __aarch64__
#include <elf.h>
#include <sys/auxv.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#endif

namespace umbra {
namespace {

// The exit status of a failure (docs/adr/0002-cli-diagnostics-on-stderr.md).
constexpr int kExitFailure = 1;

// Writes `message` to stderr and exits with kExitFailure, running no
// destructors.
[[noreturn, clang::no_sanitize("address", "thread", "undefined", "integer",
                               "implicit-conversion", "nullability")]]
void Fail(std::string_view message) {
  // Nothing is left to report a failed write to.
  static_cast<void>(write(STDERR_FILENO, message.data(), message.size()));
  _exit(kExitFailure);
}

#ifdef __x86_64__

// The fatal line names the features of x86-64-v3 that umbra uses, so the
// check knows no other level.
static_assert(std::string_view(UMBRA_ARCH) == "x86-64-v3",
              "the CPU check knows only x86-64-v3 on amd64");

// Exits the process with a fatal line unless the CPU runs UMBRA_ARCH. The
// signature is that of a .preinit_array entry, and the arguments are
// unused. The function uses no instruction past baseline x86-64, since the
// CPU may lack them. It has no sanitizer instrumentation, since the
// sanitizer runtimes may not have started.
[[clang::no_sanitize("address", "thread", "undefined", "integer",
                     "implicit-conversion", "nullability")]]
void CheckCpu(int /*argc*/, char** /*argv*/, char** /*envp*/) {
  __builtin_cpu_init();
  if (__builtin_cpu_supports(UMBRA_ARCH)) {
    return;
  }
  Fail("fatal: this CPU lacks " UMBRA_ARCH
       " (AVX2, FMA, BMI2), which umbra is built for\n");
}

#elifdef __aarch64__

// kFeatures lists the features of UMBRA_ARCH's default on arm64, so the
// check knows no other target.
static_assert(std::string_view(UMBRA_ARCH) == "armv8.2-a+fp16+dotprod+rcpc",
              "the CPU check knows only armv8.2-a+fp16+dotprod+rcpc on arm64");

// A feature of the baseline that the kernel reports to user space.
struct Feature {
  // The auxiliary vector entry whose bits hold the feature: AT_HWCAP or
  // AT_HWCAP2.
  std::uint64_t type;
  // The feature's bit in that entry, an HWCAP_ or HWCAP2_ constant of
  // <sys/auxv.h>.
  std::uint64_t bit;
  // The name that the fatal line gives the feature, such as "DOTPROD".
  std::string_view name;
};

// Every feature of armv8.2-a+fp16+dotprod+rcpc that adds instructions user
// code can run, by the Linux HWCAP that reports it. The compiler may emit
// those instructions, from code generation or the ACLE intrinsics. The list
// holds the features of the Neoverse N1 that umbra is built for, without
// its optional cryptographic extensions. It leaves out the features that
// only the kernel uses, such as PAN, LOR, VHE, RAS and UAO.
constexpr std::array kFeatures = {
    // Armv8.0-A: floating point, Advanced SIMD (NEON) and CRC32. Armv8.1-A
    // makes CRC32 mandatory.
    Feature{.type = AT_HWCAP, .bit = HWCAP_FP, .name = "FP"},
    Feature{.type = AT_HWCAP, .bit = HWCAP_ASIMD, .name = "ASIMD"},
    Feature{.type = AT_HWCAP, .bit = HWCAP_CRC32, .name = "CRC32"},
    // Armv8.1-A: the atomics of the large system extensions, and the
    // rounding doubling multiplies.
    Feature{.type = AT_HWCAP, .bit = HWCAP_ATOMICS, .name = "LSE"},
    Feature{.type = AT_HWCAP, .bit = HWCAP_ASIMDRDM, .name = "RDM"},
    // Armv8.2-A: half-precision arithmetic, scalar and vector, and the dot
    // products, both optional in Armv8.2-A. Then the cache clean to the
    // point of persistence.
    Feature{.type = AT_HWCAP, .bit = HWCAP_FPHP, .name = "FP16"},
    Feature{.type = AT_HWCAP, .bit = HWCAP_ASIMDHP, .name = "ASIMDHP"},
    Feature{.type = AT_HWCAP, .bit = HWCAP_ASIMDDP, .name = "DOTPROD"},
    Feature{.type = AT_HWCAP, .bit = HWCAP_DCPOP, .name = "DPB"},
    // Armv8.3-A: the release-consistent loads. The N1 has them as an
    // extension of Armv8.2-A.
    Feature{.type = AT_HWCAP, .bit = HWCAP_LRCPC, .name = "RCPC"},
};

// The parts of the fatal line: kPrefix, the names of the missing features
// with kSeparator between them, and kSuffix. An example:
//
//   fatal: this CPU lacks DOTPROD of armv8.2-a+fp16+dotprod+rcpc, which
//   umbra is built for
constexpr std::string_view kPrefix = "fatal: this CPU lacks ";
constexpr std::string_view kSuffix =
    " of " UMBRA_ARCH ", which umbra is built for\n";
constexpr std::string_view kSeparator = ", ";

// The length of the longest fatal line, with every feature missing. It
// counts one separator per feature, one more than the line needs.
constexpr std::size_t kMessageCapacity = [] {
  std::size_t size = kPrefix.size() + kSuffix.size();
  for (const Feature& feature : kFeatures) {
    size += feature.name.size() + kSeparator.size();
  }
  return size;
}();
static_assert(kMessageCapacity <= kCpuCheckMessageCapacity,
              "cpu_check.h gives the fatal line too little room");

// Copies `text` to the front of `rest`, the unwritten end of the message.
// Returns what is left of `rest`. The message has room for every feature,
// so `rest` is never shorter than `text`.
[[clang::no_sanitize("address", "thread", "undefined", "integer",
                     "implicit-conversion", "nullability")]]
std::span<char> Append(std::span<char> rest, std::string_view text) {
  std::ranges::copy(text, rest.begin());
  return rest.subspan(text.size());
}

}  // namespace

[[clang::no_sanitize("address", "thread", "undefined", "integer",
                     "implicit-conversion", "nullability")]]
std::string_view CpuCheckMessage(
    std::uint64_t hwcap, std::uint64_t hwcap2,
    std::span<char, kCpuCheckMessageCapacity> message) {
  std::span<char> rest = Append(message, kPrefix);
  bool missing = false;
  for (const Feature& feature : kFeatures) {
    const std::uint64_t bits = feature.type == AT_HWCAP ? hwcap : hwcap2;
    if ((bits & feature.bit) != 0) {
      continue;
    }
    if (missing) {
      rest = Append(rest, kSeparator);
    }
    rest = Append(rest, feature.name);
    missing = true;
  }
  if (!missing) {
    return {};
  }
  rest = Append(rest, kSuffix);
  return {message.data(), message.size() - rest.size()};
}

namespace {

// Exits the process with a fatal line unless the CPU has each feature of
// UMBRA_ARCH. The line, from CpuCheckMessage, names every missing feature.
// The signature is that of a .preinit_array entry, and the arguments are
// unused. The function uses no instruction past generic Armv8-A, since the
// CPU may lack them. It has no sanitizer instrumentation, since the
// sanitizer runtimes may not have started.
[[clang::no_sanitize("address", "thread", "undefined", "integer",
                     "implicit-conversion", "nullability")]]
void CheckCpu(int /*argc*/, char** /*argv*/, char** /*envp*/) {
  std::array<char, kCpuCheckMessageCapacity> message{};
  const std::string_view line =
      CpuCheckMessage(getauxval(AT_HWCAP), getauxval(AT_HWCAP2), message);
  if (!line.empty()) {
    Fail(line);
  }
}

#else
#error "umbra targets x86-64 and aarch64 only"
#endif

// The entry of .preinit_array, which the loader calls. The pointer is
// const. clang-tidy flags it anyway, for the function it points to, which
// cannot be const.
[[gnu::used, gnu::section(".preinit_array")]]
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): is const
void (*const kPreinitCheckCpu)(int, char**, char**) = CheckCpu;

}  // namespace
}  // namespace umbra
