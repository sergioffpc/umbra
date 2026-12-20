// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The check that the CPU runs UMBRA_ARCH, the baseline every build of the
// target is compiled for. On amd64 that is x86-64-v3. On arm64 it is
// Armv8.2-A with FP16, DotProd and RCPC
// (docs/adr/0029-linux-arm64-is-a-native-target.md,
// docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md). A CPU without those
// features would kill umbra with an illegal instruction, before main and
// before any message. The check runs first instead, from umbra's
// .preinit_array. It stops umbra with one fatal line that names what the
// CPU lacks.
//
// On arm64, CpuCheckMessage builds that line from the features the kernel
// reports. Tests can then check it on the features of any CPU. See
// cpu_check.cc for how the check runs.

#pragma once

#ifdef __aarch64__
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#endif

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

#ifdef __aarch64__

// The room for the fatal line, in bytes. The longest line, with every
// feature missing, fits.
inline constexpr std::size_t kCpuCheckMessageCapacity = 256;

// Returns the fatal line for a CPU, or an empty view when the CPU has every
// feature of UMBRA_ARCH. The CPU's features are `hwcap` and `hwcap2`, the
// bits of the auxiliary vector's AT_HWCAP and AT_HWCAP2. The Linux kernel
// reports them. The line reads as follows, with the features in the order
// the architecture added them:
//
//   fatal: this CPU lacks DOTPROD, RCPC of <UMBRA_ARCH>, which umbra is
//   built for
//
// The function writes the line into `message`, and the result views it.
// The function uses no instruction past generic Armv8-A and no sanitizer
// instrumentation. It runs before either can be assumed.
std::string_view CpuCheckMessage(
    std::uint64_t hwcap, std::uint64_t hwcap2,
    std::span<char, kCpuCheckMessageCapacity> message);

#endif

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
