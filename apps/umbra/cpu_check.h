// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The check that the computer's processor, its CPU, can run umbra. It runs
// before the rest of umbra, and stops umbra with one clear line when the CPU
// cannot.
//
// The problem. A program is a list of instructions for the CPU. Not every CPU
// knows the same instructions: newer ones have more. umbra uses some of the
// newer ones, because they make a render faster. The set of instructions that
// a build of umbra may use is its baseline, UMBRA_ARCH
// (docs/adr/0029-linux-arm64-is-a-native-target.md,
// docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md):
//
//   amd64   x86-64-v3, which has AVX2, FMA and BMI2
//   arm64   Armv8.2-A, with FP16, DotProd and RCPC
//
// When a CPU meets an instruction that it does not know, the program ends
// there. That may happen even before main, while C++ builds the program's
// global variables. The user would read "Illegal instruction", and nothing
// about the reason.
//
// The solution. The check comes before any code that needs the baseline:
//
//   umbra starts ──▶ CPU check ─┬─ all there ───▶ global variables ──▶ main
//                               └─ some missing ─▶ fatal line, exit status 1
//
// On arm64, CpuCheckMessage builds the fatal line from the features that the
// kernel reports. So a test can give it the features of any CPU
// (tests/cpu_check/). See cpu_check.cc for how the check runs.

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
// feature of UMBRA_ARCH. `hwcap` and `hwcap2` say what the CPU has, one bit
// per feature. They are the values that the Linux kernel gives each process
// as AT_HWCAP and AT_HWCAP2 (cpu_check.cc). The line reads as follows, with
// the features in the order the architecture added them:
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
