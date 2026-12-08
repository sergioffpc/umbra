// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The check that the CPU runs UMBRA_ARCH, the baseline every build of its
// target is compiled for (docs/adr/0029-linux-arm64-is-a-native-target.md,
// docs/adr/0059-linux-arm64-is-built-for-armv8-2-a.md): x86-64-v3 on amd64,
// Armv8.2-A with FP16, DotProd and RCPC on arm64. On a CPU without them,
// the first instruction past the CPU's features would kill umbra with an
// illegal instruction, before main and before any message. The check runs
// first instead, from umbra's .preinit_array, and stops umbra with one
// fatal line that names what the CPU lacks.
//
// On arm64 the line is built by CpuCheckMessage from the features the
// kernel reports, so that it can be checked on the features of any CPU;
// cpu_check.cc says how the check runs.

#ifndef UMBRA_APPS_UMBRA_CPU_CHECK_H_
#define UMBRA_APPS_UMBRA_CPU_CHECK_H_

#ifdef __aarch64__
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#endif

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

#ifdef __aarch64__

// The room the fatal line needs: the longest line, with every feature
// missing, is shorter.
inline constexpr std::size_t kCpuCheckMessageCapacity = 256;

// Returns the fatal line for a CPU whose features are the bits `hwcap` and
// `hwcap2` of the auxiliary vector's AT_HWCAP and AT_HWCAP2, as the Linux
// kernel reports them: "fatal: this CPU lacks DOTPROD, RCPC of <UMBRA_ARCH>,
// which umbra is built for\n", with the features in the order the
// architecture added them. It is empty when the CPU has every feature of
// UMBRA_ARCH. The line is written into `message`, which the result views.
// It uses no instruction past generic Armv8-A and no sanitizer
// instrumentation, since it runs before either may be assumed.
std::string_view CpuCheckMessage(
    std::uint64_t hwcap, std::uint64_t hwcap2,
    std::span<char, kCpuCheckMessageCapacity> message);

#endif

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_CPU_CHECK_H_
