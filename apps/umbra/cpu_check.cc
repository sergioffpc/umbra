// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the CPU check of cpu_check.h runs. It runs from umbra's
// .preinit_array, which the dynamic loader calls before the initializers of
// every library and of umbra itself. This file is compiled for the target's
// baseline, x86-64 or generic Armv8-A (UMBRA_ARCH_BASELINE in
// cmake/UmbraCompiler.cmake), the check is not sanitized, and it calls only
// the CPU detection of compiler-rt or libc and libc's memmove, write and
// _exit, which use no instruction past the baseline either: libc picks its
// memmove for the CPU it runs on. In sanitizer builds the sanitizer
// runtime's own .preinit_array entry may run first.
//
// 1. The loader calls kPreinitCheckCpu's function, CheckCpu, with main's
//    arguments, before any initializer.
// 2. On amd64, CheckCpu fills compiler-rt's table of CPU features from CPUID
//    and asks it whether the CPU supports every feature of x86-64-v3.
// 3. On arm64, where user code cannot read the CPU's ID registers on its
//    own, it reads the features the kernel found, the bits of the auxiliary
//    vector's AT_HWCAP and AT_HWCAP2 (through getauxval), and
//    CpuCheckMessage checks each feature of UMBRA_ARCH that the compiler may
//    emit in user code.
// 4. When one is missing, it writes one fatal line to stderr and exits
//    with 1, without running destructors or atexit handlers, none of which
//    exist yet. On arm64 the line names the missing features.
//
// Sources:
// - The Linux kernel, "ARM64 ELF hwcaps",
//   Documentation/arch/arm64/elf_hwcaps.rst; the HWCAP bits and the ID
//   register fields each one reports.
// - Arm, "Arm Architecture Reference Manual for A-profile architecture",
//   DDI 0487; the features of Armv8.2-A and the extensions before it.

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

// Writes `message` to stderr and exits with kExitFailure.
[[noreturn, clang::no_sanitize("address", "thread", "undefined", "integer",
                               "implicit-conversion", "nullability")]]
void Fail(std::string_view message) {
  // Nothing is left to report a failed write to.
  static_cast<void>(write(STDERR_FILENO, message.data(), message.size()));
  _exit(kExitFailure);
}

#ifdef __x86_64__

// The message names the features of x86-64-v3 that umbra uses.
static_assert(std::string_view(UMBRA_ARCH) == "x86-64-v3",
              "the CPU check knows only x86-64-v3 on amd64");

// Exits the process with a fatal message unless the CPU runs UMBRA_ARCH.
// The signature is that of a .preinit_array entry; the arguments are unused.
// It must use no instruction past baseline x86-64 and no sanitizer
// instrumentation: the CPU may lack the one, and the sanitizer runtimes may
// not have started when it runs.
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

// The features below are those of UMBRA_ARCH's default on arm64.
static_assert(std::string_view(UMBRA_ARCH) == "armv8.2-a+fp16+dotprod+rcpc",
              "the CPU check knows only armv8.2-a+fp16+dotprod+rcpc on arm64");

// A feature of the baseline that the kernel reports to user space.
struct Feature {
  // The auxiliary vector entry whose bits hold it: AT_HWCAP or AT_HWCAP2.
  std::uint64_t type;
  // Its bit in that entry, an HWCAP_ or HWCAP2_ constant of <sys/auxv.h>.
  std::uint64_t bit;
  // Its name in the message, as the Arm architecture names it.
  std::string_view name;
};

// Every feature of armv8.2-a+fp16+dotprod+rcpc that adds instructions user
// code can run, and so that the compiler may emit, from code generation or
// the ACLE intrinsics, by the Linux HWCAP that reports it: the features of
// the Neoverse N1 that umbra is built for, without its optional
// cryptographic extensions. The features that only the kernel uses (PAN,
// LOR, VHE, RAS, UAO and the like) are left out.
constexpr std::array kFeatures = {
    // Armv8.0-A: floating point and Advanced SIMD (NEON), and CRC32, which
    // Armv8.1-A makes mandatory.
    Feature{.type = AT_HWCAP, .bit = HWCAP_FP, .name = "FP"},
    Feature{.type = AT_HWCAP, .bit = HWCAP_ASIMD, .name = "ASIMD"},
    Feature{.type = AT_HWCAP, .bit = HWCAP_CRC32, .name = "CRC32"},
    // Armv8.1-A: the large system extensions' atomics, and the rounding
    // doubling multiplies.
    Feature{.type = AT_HWCAP, .bit = HWCAP_ATOMICS, .name = "LSE"},
    Feature{.type = AT_HWCAP, .bit = HWCAP_ASIMDRDM, .name = "RDM"},
    // Armv8.2-A: half-precision arithmetic, scalar and vector, and the dot
    // products, both optional there, and the cache clean to the point of
    // persistence.
    Feature{.type = AT_HWCAP, .bit = HWCAP_FPHP, .name = "FP16"},
    Feature{.type = AT_HWCAP, .bit = HWCAP_ASIMDHP, .name = "ASIMDHP"},
    Feature{.type = AT_HWCAP, .bit = HWCAP_ASIMDDP, .name = "DOTPROD"},
    Feature{.type = AT_HWCAP, .bit = HWCAP_DCPOP, .name = "DPB"},
    // Armv8.3-A's release-consistent loads, which the N1 has as an
    // extension of Armv8.2-A.
    Feature{.type = AT_HWCAP, .bit = HWCAP_LRCPC, .name = "RCPC"},
};

// The fatal line is kPrefix, the names of the missing features with
// kSeparator between them, and kSuffix: "fatal: this CPU lacks DOTPROD of
// armv8.2-a+fp16+dotprod+rcpc, which umbra is built for".
constexpr std::string_view kPrefix = "fatal: this CPU lacks ";
constexpr std::string_view kSuffix =
    " of " UMBRA_ARCH ", which umbra is built for\n";
constexpr std::string_view kSeparator = ", ";

// The longest message: every feature missing.
constexpr std::size_t kMessageCapacity = [] {
  std::size_t size = kPrefix.size() + kSuffix.size();
  for (const Feature& feature : kFeatures) {
    size += feature.name.size() + kSeparator.size();
  }
  return size;
}();
static_assert(kMessageCapacity <= kCpuCheckMessageCapacity,
              "cpu_check.h gives the fatal line too little room");

// Copies `text` to the front of `rest`, the unwritten end of the message,
// and returns what is left of it. The message has room for every feature,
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

// Exits the process with a fatal message, naming every missing feature,
// unless the CPU has each feature of UMBRA_ARCH (CpuCheckMessage). The
// signature is that of a .preinit_array entry; the arguments are unused.
// It must use no instruction past generic Armv8-A and no sanitizer
// instrumentation: the CPU may lack the one, and the sanitizer runtimes may
// not have started when it runs.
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

// The entry of .preinit_array, which the loader calls. The pointer is const;
// the check flags the function it points to, which cannot be.
[[gnu::used, gnu::section(".preinit_array")]]
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): is const
void (*const kPreinitCheckCpu)(int, char**, char**) = CheckCpu;

}  // namespace
}  // namespace umbra
