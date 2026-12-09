// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the arm64 CPU check of apps/umbra/cpu_check.h on the HWCAP bits
// that the Linux kernel reports for real cores, as their /proc/cpuinfo
// lists them. The Neoverse N1 of Ampere Altra and AWS Graviton2, the
// oldest cores umbra's Armv8.2-A baseline is for, and the Apple M1 pass.
// The Cortex-A72, an Armv8.0-A core, fails with a line that names each
// feature of the baseline it lacks, and a core without one optional
// feature of the baseline fails naming that one alone. amd64 asks the
// compiler's CPU detection instead and has nothing here to check.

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

// The HWCAP bits of a Neoverse N1: fp asimd evtstrm aes pmull sha1 sha2
// crc32 atomics fphp asimdhp cpuid asimdrdm lrcpc dcpop asimddp ssbs, and
// none in HWCAP2.
constexpr std::uint64_t kNeoverseN1 =
    HWCAP_FP | HWCAP_ASIMD | HWCAP_EVTSTRM | HWCAP_AES | HWCAP_PMULL |
    HWCAP_SHA1 | HWCAP_SHA2 | HWCAP_CRC32 | HWCAP_ATOMICS | HWCAP_FPHP |
    HWCAP_ASIMDHP | HWCAP_CPUID | HWCAP_ASIMDRDM | HWCAP_LRCPC | HWCAP_DCPOP |
    HWCAP_ASIMDDP | HWCAP_SSBS;

TEST(CpuCheckTest, TheNeoverseN1Passes) {
  std::array<char, kCpuCheckMessageCapacity> message{};
  EXPECT_EQ(CpuCheckMessage(kNeoverseN1, 0, message), "");
}

TEST(CpuCheckTest, TheAppleM1Passes) {
  // fp asimd evtstrm aes pmull sha1 sha2 crc32 atomics fphp asimdhp cpuid
  // asimdrdm jscvt fcma lrcpc dcpop sha3 asimddp sha512 asimdfhm dit uscat
  // ilrcpc flagm sb paca pacg, and dcpodp flagm2 frint in HWCAP2.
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

TEST(CpuCheckTest, TheCortexA72FailsNamingEveryFeatureItLacks) {
  // fp asimd evtstrm crc32 cpuid: Armv8.0-A with CRC32.
  const std::uint64_t hwcap =
      HWCAP_FP | HWCAP_ASIMD | HWCAP_EVTSTRM | HWCAP_CRC32 | HWCAP_CPUID;
  std::array<char, kCpuCheckMessageCapacity> message{};
  EXPECT_EQ(CpuCheckMessage(hwcap, 0, message),
            "fatal: this CPU lacks LSE, RDM, FP16, ASIMDHP, DOTPROD, DPB, "
            "RCPC of armv8.2-a+fp16+dotprod+rcpc, which umbra is built for\n");
}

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
