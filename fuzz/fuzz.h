// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the fuzz targets of fuzz/ share. They share the input that libFuzzer
// hands a target, as bytes. They also share the check that stops a run when a
// parser breaks its contract. This file owns umbra's account of fuzzing.
//
// Fuzzing. umbra fuzzes its own parsers of bytes that come from outside the
// build. Three parsers read the network:
//
// - the mDNS messages of any machine on the link (src/base/bridge/mdns);
// - the frames and greetings of a connection between a coordinator node and a
//   render node (src/network/transport);
// - the messages of a run that cross that connection once its greetings are
//   done (src/network/protocol/protocol.cc).
//
// Three parsers read files:
//
// - the photometry of an IES profile, which comes with a scene's assets
//   (include/umbra/render/frontend/ies/ies_photometry.h);
// - the profile's TILT data (include/umbra/render/frontend/ies/ies_tilt.h);
// - the checkpoint of a run directory (src/coordinator/checkpoint/resume.cc).
//
// The contract. A parser of such bytes must take any input. It gives a value
// or an error. It never reads out of bounds, overflows or leaks. It never
// allocates more than the bytes it was given call for.
//
// The search. A fuzz target hands its parser inputs that libFuzzer makes up.
// libFuzzer calls LLVMFuzzerTestOneInput once per input. It keeps the inputs
// that reach code no earlier input reached, and mutates those into new ones.
// This is coverage-guided fuzzing.
//
// The crash. The sanitizers (AddressSanitizer, UndefinedBehaviorSanitizer)
// and libc++'s hardening turn every bad access and undefined operation into a
// crash. A target's check of the parser's contract crashes too. So a wrong
// answer also stops the run.
//
// The seeds. Each target starts from a seed corpus of valid inputs
// (fuzz/seeds.cc). The seeds are messages and checkpoints that their encoders
// write, and IES files like those of the tests. So a target explores what a
// peer really sends and a file really holds. Then it explores what lies
// around them.
//
// Sources: The LLVM Project, "libFuzzer – a library for coverage-guided fuzz
// testing", https://llvm.org/docs/LibFuzzer.html.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <print>
#include <span>
#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::fuzz {

// The `size` bytes at `data`, an input that libFuzzer hands a target. `data`
// may be null when `size` is 0.
[[nodiscard]] inline std::span<const std::byte> InputBytes(
    const std::uint8_t* UMBRA_NULLABLE data, std::size_t size) {
  if (data == nullptr || size == 0) {
    return {};
  }
  // SAFETY: libFuzzer hands `size` readable bytes at `data`.
  UMBRA_UNSAFE_BUFFER_BEGIN
  return std::as_bytes(std::span(data, size));
  UMBRA_UNSAFE_BUFFER_END
}

// The `size` bytes at `data`, as InputBytes gives them, but as characters.
// Such an input is the text of a file.
[[nodiscard]] inline std::string_view InputText(
    const std::uint8_t* UMBRA_NULLABLE data, std::size_t size) {
  if (data == nullptr || size == 0) {
    return {};
  }
  // SAFETY: libFuzzer hands `size` readable bytes at `data`, and a char may
  // alias any object.
  UMBRA_UNSAFE_BUFFER_BEGIN
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the bytes
  // are viewed as chars, which may alias any object.
  return {reinterpret_cast<const char*>(data), size};
  UMBRA_UNSAFE_BUFFER_END
}

// Stops the run unless `holds`. `broken` names the part of the contract that
// does not hold. libFuzzer reports the abort as a crash, and keeps the input
// that caused it.
inline void Require(bool holds, std::string_view broken) {
  if (holds) {
    return;
  }
  std::println(stderr, "fuzz: the contract does not hold: {}", broken);
  std::abort();
}

}  // namespace umbra::fuzz

// The entry point that libFuzzer calls with each input, `size` bytes at
// `data`. Each target defines it.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* UMBRA_NULLABLE data,
                                      std::size_t size);

UMBRA_ASSUME_NONNULL_END
