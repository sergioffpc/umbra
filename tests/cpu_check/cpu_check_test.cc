// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of umbra's check of the CPU on arm64 (apps/umbra/cpu_check.h).
//
// What is checked. umbra is compiled for a baseline: the instructions that it
// expects of every CPU. On arm64 that is Armv8.2-A with a few extensions
// (docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md). An older CPU lacks
// some of them, and would stop umbra in the middle with no word of why. So
// umbra looks at the CPU before anything else. When a feature is missing, it
// prints one fatal line that names it, and exits.
//
// How the tests reach other CPUs. The Linux kernel tells a program what the CPU
// can do as numbers of 64 bits, HWCAP and HWCAP2, with one bit per feature. The
// check is a function of these two numbers. So the tests give it the bits of
// real cores, as the cores' /proc/cpuinfo lists them, whatever CPU runs the
// tests:
//
//   core            bits                          the check
//   Neoverse N1     the whole baseline            passes
//   Apple M1        the baseline and more         passes
//   Cortex-A72      an older CPU's, Armv8.0-A     fails, names all it lacks
//   Neoverse N1     all but the dot products      fails, names them alone
//
// The Neoverse N1 is the core of the Ampere Altra and of AWS Graviton2. It is
// the oldest core that the baseline is for.
//
// On amd64, the check asks the compiler's own CPU detection, and no function
// takes the features of another CPU. So this file has no test there.

#include "cpu_check.h"

#include <gtest/gtest.h>

#ifdef __aarch64__
#include <sys/auxv.h>

#include <array>
#include <cstdint>
#endif

namespace umbra::cpu_check {
namespace {

#ifdef __aarch64__

// The HWCAP bits of a Neoverse N1, with no bits in HWCAP2. Its
// /proc/cpuinfo lists these features:
//
//   fp asimd evtstrm aes pmull sha1 sha2 crc32 atomics fphp asimdhp cpuid
//   asimdrdm lrcpc dcpop asimddp ssbs
constexpr std::uint64_t kNeoverseN1 =
    HWCAP_FP | HWCAP_ASIMD | HWCAP_EVTSTRM | HWCAP_AES | HWCAP_PMULL |
    HWCAP_SHA1 | HWCAP_SHA2 | HWCAP_CRC32 | HWCAP_ATOMICS | HWCAP_FPHP |
    HWCAP_ASIMDHP | HWCAP_CPUID | HWCAP_ASIMDRDM | HWCAP_LRCPC | HWCAP_DCPOP |
    HWCAP_ASIMDDP | HWCAP_SSBS;

// A core with every feature of the baseline passes, with no message. The case
// is the Neoverse N1.
TEST(CpuCheckTest, TheNeoverseN1Passes) {
  std::array<char, kCpuCheckMessageCapacity> message{};
  EXPECT_EQ(CpuCheckMessage(kNeoverseN1, 0, message), "");
}

// A core with features beyond the baseline passes too, with no message. The
// case is the Apple M1.
TEST(CpuCheckTest, TheAppleM1Passes) {
  // The M1's /proc/cpuinfo lists these features. The last three are in
  // HWCAP2, the others in HWCAP:
  //
  //   fp asimd evtstrm aes pmull sha1 sha2 crc32 atomics fphp asimdhp cpuid
  //   asimdrdm jscvt fcma lrcpc dcpop sha3 asimddp sha512 asimdfhm dit uscat
  //   ilrcpc flagm sb paca pacg dcpodp flagm2 frint
  const std::uint64_t hwcap =
      HWCAP_FP | HWCAP_ASIMD | HWCAP_EVTSTRM | HWCAP_AES | HWCAP_PMULL |
      HWCAP_SHA1 | HWCAP_SHA2 | HWCAP_CRC32 | HWCAP_ATOMICS | HWCAP_FPHP |
      HWCAP_ASIMDHP | HWCAP_CPUID | HWCAP_ASIMDRDM | HWCAP_JSCVT | HWCAP_FCMA |
      HWCAP_LRCPC | HWCAP_DCPOP | HWCAP_SHA3 | HWCAP_ASIMDDP | HWCAP_SHA512 |
      HWCAP_ASIMDFHM | HWCAP_DIT | HWCAP_USCAT | HWCAP_ILRCPC | HWCAP_FLAGM |
      HWCAP_SB | HWCAP_PACA | HWCAP_PACG;
  const std::uint64_t hwcap2 = HWCAP2_DCPODP | HWCAP2_FLAGM2 | HWCAP2_FRINT;
  std::array<char, kCpuCheckMessageCapacity> message{};
  EXPECT_EQ(CpuCheckMessage(hwcap, hwcap2, message), "");
}

// A core older than the baseline fails, and its fatal line names every
// feature of the baseline it lacks. The case is the Cortex-A72, an Armv8.0-A
// core.
TEST(CpuCheckTest, TheCortexA72FailsNamingEveryFeatureItLacks) {
  // The Cortex-A72 lists fp asimd evtstrm crc32 cpuid: Armv8.0-A with CRC32.
  const std::uint64_t hwcap =
      HWCAP_FP | HWCAP_ASIMD | HWCAP_EVTSTRM | HWCAP_CRC32 | HWCAP_CPUID;
  std::array<char, kCpuCheckMessageCapacity> message{};
  EXPECT_EQ(CpuCheckMessage(hwcap, 0, message),
            "fatal: this CPU lacks LSE, RDM, FP16, ASIMDHP, DOTPROD, DPB, "
            "RCPC of armv8.2-a+fp16+dotprod+rcpc, which umbra is built for\n");
}

// A core that lacks one feature of the baseline fails, and its fatal line
// names that feature alone. The case is a Neoverse N1 without the dot
// products.
TEST(CpuCheckTest, ACoreWithoutTheDotProductsFailsNamingThemAlone) {
  std::array<char, kCpuCheckMessageCapacity> message{};
  EXPECT_EQ(
      CpuCheckMessage(kNeoverseN1 & ~std::uint64_t{HWCAP_ASIMDDP}, 0, message),
      "fatal: this CPU lacks DOTPROD of armv8.2-a+fp16+dotprod+rcpc, "
      "which umbra is built for\n");
}

#endif

}  // namespace
}  // namespace umbra::cpu_check
