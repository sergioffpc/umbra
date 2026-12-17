// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the arm64 CPU check of apps/umbra/cpu_check.h. The check reads the
// HWCAP bits that the Linux kernel reports for a CPU. The tests feed it the
// bits of real cores, as their /proc/cpuinfo lists them:
//
// - The Neoverse N1 passes. Ampere Altra and AWS Graviton2 use it. It is
//   the oldest core that umbra's Armv8.2-A baseline is for.
// - The Apple M1 passes.
// - The Cortex-A72, an Armv8.0-A core, fails. Its fatal line names each
//   feature of the baseline it lacks.
// - A core that lacks one feature of the baseline fails. Its fatal line names
//   that feature alone.
//
// On amd64, the check asks the compiler's CPU detection instead. That path
// has nothing to test here.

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

// A core with every feature of the baseline passes with no message. The
// case is the Neoverse N1.
TEST(CpuCheckTest, TheNeoverseN1Passes) {
  std::array<char, kCpuCheckMessageCapacity> message{};
  EXPECT_EQ(CpuCheckMessage(kNeoverseN1, 0, message), "");
}

// A core with features beyond the baseline passes with no message. The case
// is the Apple M1.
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
