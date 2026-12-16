// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the fuzz targets of fuzz/ share: the input libFuzzer hands a
// target, as bytes, and the check that stops a run when a parser breaks its
// contract. This file owns umbra's account of fuzzing.
//
// Fuzzing. umbra fuzzes its own parsers of bytes that come from outside the
// build. Three read the network: the mDNS messages of any machine on the link
// (src/ext/mdns), the frames and greetings of a connection between a
// coordinator and a render node (src/cluster), and the messages of a run that
// cross that connection once its greetings are done (src/remote/protocol.cc).
// Three read files: the photometry of an IES profile, which comes with a
// scene's assets (src/delegate/ies_photometry.h), its TILT data
// (src/delegate/ies_tilt.h), and the checkpoint of a run directory
// (src/resume/resume.cc). A parser of such bytes must take any input: it gives
// a value or an error, and never reads out of bounds, overflows, leaks, or
// allocates more than the bytes it was given call for. A fuzz target hands its
// parser inputs that libFuzzer makes up: it calls LLVMFuzzerTestOneInput once
// per input, keeps the inputs that reach code no earlier input reached
// (coverage-guided fuzzing) and mutates those into new ones. The sanitizers
// (AddressSanitizer, UndefinedBehaviorSanitizer) and libc++'s hardening turn
// every bad access and undefined operation into a crash, and so does a target's
// check of the parser's contract, so that a wrong answer stops the run too.
// Each target starts from a seed corpus of valid inputs (fuzz/seeds.cc),
// messages and checkpoints written by their encoders and IES files like those
// of the tests, so that it explores what a peer really sends and a file really
// holds before it explores what lies around them.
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

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::fuzz {

// The `size` bytes at `data`, an input libFuzzer hands a target; `data` may
// be null when `size` is 0.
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

// The `size` bytes at `data`, as InputBytes, as characters: an input that is
// the text of a file.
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

// Stops the run with `broken`, the part of the contract that does not hold,
// unless `holds`: libFuzzer reports the abort as a crash and keeps the input
// that caused it.
inline void Require(bool holds, std::string_view broken) {
  if (holds) {
    return;
  }
  std::println(stderr, "fuzz: the contract does not hold: {}", broken);
  std::abort();
}

}  // namespace umbra::fuzz

// The entry point libFuzzer calls with each input, `size` bytes at `data`,
// which each target defines.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* UMBRA_NULLABLE data,
                                      std::size_t size);

UMBRA_ASSUME_NONNULL_END
