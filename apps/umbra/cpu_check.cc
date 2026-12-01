// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The check that the CPU runs UMBRA_ARCH, the baseline every build of its
// target is compiled for (docs/adr/0029-linux-arm64-is-a-native-target.md):
// x86-64-v3 on amd64, the Apple M2's features on arm64. On a CPU without
// them, the first instruction past the CPU's features would kill umbra with
// an illegal instruction, before main and before any message.
//
// The check runs from umbra's .preinit_array, which the dynamic loader calls
// before the initializers of every library and of umbra itself. This file is
// compiled for the target's baseline, x86-64 or generic Armv8-A
// (UMBRA_ARCH_BASELINE in cmake/UmbraCompiler.cmake), the check is not
// sanitized, and it calls only the CPU detection of compiler-rt or libc and
// libc's write and _exit, which use no instruction past the baseline either.
// In sanitizer builds the sanitizer runtime's own .preinit_array entry may
// run first.
//
// 1. The loader calls kPreinitCheckCpu's function, CheckCpu, with main's
//    arguments, before any initializer.
// 2. On amd64, CheckCpu fills compiler-rt's table of CPU features from CPUID
//    and asks it whether the CPU supports every feature of x86-64-v3.
// 3. On arm64, where user code cannot read the CPU's ID registers on its
//    own, it reads the features the kernel found, the bits of the auxiliary
//    vector's AT_HWCAP and AT_HWCAP2 (through getauxval), and checks each
//    feature of -mcpu=apple-m2 that the compiler may emit in user code.
// 4. When one is missing, it writes one fatal line to stderr and exits
//    with 1, without running destructors or atexit handlers, none of which
//    exist yet. On arm64 the line names the missing features.
//
// Sources:
// - The Linux kernel, "ARM64 ELF hwcaps",
//   Documentation/arch/arm64/elf_hwcaps.rst; the HWCAP bits and the ID
//   register fields each one reports.
// - Arm, "Arm Architecture Reference Manual for A-profile architecture",
//   DDI 0487; the features of Armv8.6-A and the extensions before it.

#include <unistd.h>

#include <string_view>

#ifdef __aarch64__
#include <sys/auxv.h>

#include <array>
#include <cstddef>
#endif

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

// The features below are those of -mcpu=apple-m2.
static_assert(std::string_view(UMBRA_ARCH) == "apple-m2",
              "the CPU check knows only apple-m2 on arm64");

// A feature of the M2 that the kernel reports to user space.
struct Feature {
  // The auxiliary vector entry whose bits hold it: AT_HWCAP or AT_HWCAP2.
  unsigned long type;
  // Its bit in that entry, an HWCAP_ or HWCAP2_ constant of <sys/auxv.h>.
  unsigned long bit;
  // Its name in the message, as the Arm architecture names it.
  std::string_view name;
};

// Every feature of -mcpu=apple-m2 that adds instructions user code can run,
// and so that the compiler may emit, from code generation or the ACLE
// intrinsics, by the Linux HWCAP that reports it. Armv8.6-A's features that
// only the kernel uses (FGT, AMU, ECV, PAN, VHE and the like) are left out;
// so are DIT and SSBS, PSTATE bits that only inline assembly sets, EVTSTRM
// and CPUID, services of the kernel, and BTI, whose landing pads are in the
// hint space and run as no-ops on a core without it (the arm64 runners of
// GitHub Actions do not report it).
constexpr std::array kFeatures = {
    // Armv8.0-A: floating point and Advanced SIMD (NEON).
    Feature{AT_HWCAP, HWCAP_FP, "FP"},
    Feature{AT_HWCAP, HWCAP_ASIMD, "ASIMD"},
    // The cryptographic extensions, and CRC32.
    Feature{AT_HWCAP, HWCAP_AES, "AES"},
    Feature{AT_HWCAP, HWCAP_PMULL, "PMULL"},
    Feature{AT_HWCAP, HWCAP_SHA1, "SHA1"},
    Feature{AT_HWCAP, HWCAP_SHA2, "SHA2"},
    Feature{AT_HWCAP, HWCAP_SHA3, "SHA3"},
    Feature{AT_HWCAP, HWCAP_SHA512, "SHA512"},
    Feature{AT_HWCAP, HWCAP_CRC32, "CRC32"},
    // Armv8.1-A: the large system extensions' atomics, and the rounding
    // doubling multiplies.
    Feature{AT_HWCAP, HWCAP_ATOMICS, "LSE"},
    Feature{AT_HWCAP, HWCAP_ASIMDRDM, "RDM"},
    // Armv8.2-A: half-precision arithmetic, its fused multiply-add into
    // single precision, the dot products, and the cache clean to the point
    // of persistence.
    Feature{AT_HWCAP, HWCAP_FPHP, "FP16"},
    Feature{AT_HWCAP, HWCAP_ASIMDHP, "ASIMDHP"},
    Feature{AT_HWCAP, HWCAP_ASIMDFHM, "FP16FML"},
    Feature{AT_HWCAP, HWCAP_ASIMDDP, "DOTPROD"},
    Feature{AT_HWCAP, HWCAP_DCPOP, "DPB"},
    // Armv8.3-A: JavaScript conversion, complex numbers, release-consistent
    // loads and pointer authentication.
    Feature{AT_HWCAP, HWCAP_JSCVT, "JSCVT"},
    Feature{AT_HWCAP, HWCAP_FCMA, "FCMA"},
    Feature{AT_HWCAP, HWCAP_LRCPC, "RCPC"},
    Feature{AT_HWCAP, HWCAP_PACA, "PAUTH"},
    Feature{AT_HWCAP, HWCAP_PACG, "PACG"},
    // Armv8.4-A: the flag manipulation instructions, the unaligned atomics
    // of LSE2 (single-copy atomic 128-bit loads and stores) and the
    // release-consistent loads with an offset.
    Feature{AT_HWCAP, HWCAP_FLAGM, "FLAGM"},
    Feature{AT_HWCAP, HWCAP_USCAT, "LSE2"},
    Feature{AT_HWCAP, HWCAP_ILRCPC, "RCPC2"},
    // Armv8.5-A: more flag manipulation, the rounding to 32- and 64-bit
    // integers, the speculation barrier and the cache clean to the point of
    // deep persistence.
    Feature{AT_HWCAP2, HWCAP2_FLAGM2, "FLAGM2"},
    Feature{AT_HWCAP2, HWCAP2_FRINT, "FRINT"},
    Feature{AT_HWCAP, HWCAP_SB, "SB"},
    Feature{AT_HWCAP2, HWCAP2_DCPODP, "DPB2"},
    // Armv8.6-A: bfloat16 and the 8-bit integer matrix multiplies.
    Feature{AT_HWCAP2, HWCAP2_BF16, "BF16"},
    Feature{AT_HWCAP2, HWCAP2_I8MM, "I8MM"},
};

// The fatal line is kPrefix, the names of the missing features with
// kSeparator between them, and kSuffix: "fatal: this CPU lacks BF16, I8MM of
// apple-m2, which umbra is built for".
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

// Appends `text` to `message` at `size`, which it advances. The message
// has room for every feature, so nothing is cut.
[[clang::no_sanitize("address", "thread", "undefined", "integer",
                     "implicit-conversion", "nullability")]]
void Append(std::array<char, kMessageCapacity>& message, std::size_t& size,
            std::string_view text) {
  for (const char c : text) {
    message[size++] = c;
  }
}

// Exits the process with a fatal message, naming every missing feature,
// unless the CPU has each feature of kFeatures. The signature is that of a
// .preinit_array entry; the arguments are unused. It must use no
// instruction past generic Armv8-A and no sanitizer instrumentation: the
// CPU may lack the one, and the sanitizer runtimes may not have started when
// it runs.
[[clang::no_sanitize("address", "thread", "undefined", "integer",
                     "implicit-conversion", "nullability")]]
void CheckCpu(int /*argc*/, char** /*argv*/, char** /*envp*/) {
  const unsigned long hwcap = getauxval(AT_HWCAP);
  const unsigned long hwcap2 = getauxval(AT_HWCAP2);
  std::array<char, kMessageCapacity> message{};
  std::size_t size = 0;
  Append(message, size, kPrefix);
  bool missing = false;
  for (const Feature& feature : kFeatures) {
    const unsigned long bits = feature.type == AT_HWCAP ? hwcap : hwcap2;
    if ((bits & feature.bit) != 0) {
      continue;
    }
    if (missing) {
      Append(message, size, kSeparator);
    }
    Append(message, size, feature.name);
    missing = true;
  }
  if (!missing) {
    return;
  }
  Append(message, size, kSuffix);
  Fail(std::string_view(message.data(), size));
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
