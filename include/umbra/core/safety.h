// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Safety annotation macros. They give clang the information its lifetime,
// nullability, thread-safety and buffer-usage analyses need; the warnings
// those analyses emit are errors (see cmake/UmbraSafety.cmake). Beside them,
// the assertions check at run time what no type and no analysis can see, the
// invariants that hold between structures and the contracts of the rendering
// code, and end the process when one breaks
// (docs/adr/0059-invariants-no-type-expresses-are-asserted.md).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <source_location>
#include <string_view>

#if __has_feature(realtime_sanitizer)
#include <sanitizer/rtsan_interface.h>
#endif

// Lifetimes.

// Marks a parameter (or, after a member function's parameter list, `this`)
// whose referent the return value may refer to. Required on every function
// that returns a reference, pointer, span or view derived from `this` or a
// parameter.
#define UMBRA_LIFETIMEBOUND [[clang::lifetimebound]]

// Marks a parameter whose referent is stored in `entity` (a parameter name,
// or `global`), so it must outlive it.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage): wraps an attribute.
#define UMBRA_LIFETIME_CAPTURE_BY(entity) [[clang::lifetime_capture_by(entity)]]

// Marks a parameter of a member function whose referent the object stores,
// so it must outlive the object.
#define UMBRA_LIFETIME_CAPTURE_BY_THIS [[clang::lifetime_capture_by_this]]

// Marks a class that owns the data it refers to (a container).
#define UMBRA_OWNER [[gsl::Owner]]

// Marks a class that refers to data owned elsewhere (a view or iterator).
#define UMBRA_POINTER [[gsl::Pointer]]

// Nullability.

// Pointers declared between these macros are non-null unless marked
// UMBRA_NULLABLE. Every header wraps its declarations in them.
#define UMBRA_ASSUME_NONNULL_BEGIN _Pragma("clang assume_nonnull begin")
#define UMBRA_ASSUME_NONNULL_END _Pragma("clang assume_nonnull end")

// Marks a pointer that may be null: `int* UMBRA_NULLABLE p`.
#define UMBRA_NULLABLE _Nullable

// Thread safety.

// Marks a class as a capability (a lock) named `name` in diagnostics.
#define UMBRA_CAPABILITY(name) __attribute__((capability(name)))

// Marks an RAII class that holds a capability for its lifetime.
#define UMBRA_SCOPED_CAPABILITY __attribute__((scoped_lockable))

// Marks data that may be accessed only while holding `capability`.
#define UMBRA_GUARDED_BY(capability) __attribute__((guarded_by(capability)))

// Marks a pointer whose pointee may be accessed only while holding
// `capability`.
#define UMBRA_PT_GUARDED_BY(capability) \
  __attribute__((pt_guarded_by(capability)))

// Marks a function that must be called while holding the capabilities.
#define UMBRA_REQUIRES(...) __attribute__((requires_capability(__VA_ARGS__)))

// Marks a function that must be called without holding the capabilities.
#define UMBRA_EXCLUDES(...) __attribute__((locks_excluded(__VA_ARGS__)))

// Marks a function that acquires the capabilities (or `this`).
#define UMBRA_ACQUIRE(...) __attribute__((acquire_capability(__VA_ARGS__)))

// Marks a function that releases the capabilities (or `this`).
#define UMBRA_RELEASE(...) __attribute__((release_capability(__VA_ARGS__)))

// Unsafe buffer usage.

// Pointer arithmetic and raw indexing are allowed only between these macros,
// immediately preceded by a `// SAFETY:` comment explaining why the access is
// sound.
#define UMBRA_UNSAFE_BUFFER_BEGIN _Pragma("clang unsafe_buffer_usage begin")
#define UMBRA_UNSAFE_BUFFER_END _Pragma("clang unsafe_buffer_usage end")

// Invariants.
//
// An invariant that no type expresses, and whose violation would corrupt
// state silently, is asserted where it lives, with a sentence that says why
// it always holds: UMBRA_ASSERT(condition, "why it always holds"). The
// criterion, and what is not asserted (input and failures of the system,
// which stay std::expected), are in CONTRIBUTING.md, "Invariants".
//
// A broken assertion writes one line on stderr, then abort()s, so that the
// crash report of apps/umbra/crash_report.h follows it with the stack:
//
//   fatal: invariant broken: <why> (<condition>), at <file>:<line> in <f>
//
// with <f> the function it stands in. The line is written straight to the
// C library's stderr, which is unbuffered, not through the log
// (include/umbra/core/log.h): an invariant may break where the log's own
// lock is held, or in a module that links no log, such as the GPU module and
// the bridges, and nothing is formatted, so nothing is allocated. The line
// goes in pieces, so two threads that break invariants at once may mix
// theirs; the first abort ends the process.

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core::safety_internal {

// Writes `text` on stderr as it is, at once: stderr is unbuffered, so it is
// out before the abort that follows.
inline void WriteStderr(std::string_view text) {
  // SAFETY: fwrite reads text.size() bytes from text.data(), which the
  // view holds.
  UMBRA_UNSAFE_BUFFER_BEGIN
  // A write that fails leaves the abort that follows to say it.
  static_cast<void>(std::fwrite(text.data(), 1, text.size(), stderr));
  UMBRA_UNSAFE_BUFFER_END
}

// Writes `number`, in decimal, on stderr: a source line, without a format
// that may allocate. By hand rather than with std::to_chars, whose pointer
// range would need an unsafe buffer region.
inline void WriteDecimal(std::uint_least32_t number) {
  // The 10 digits of the largest 32-bit number, filled from the last.
  std::array<char, 10> digits{};
  // The index of the first digit written; 0 has one digit too.
  std::size_t first = digits.size();
  while (first > 0) {
    --first;
    digits.at(first) = static_cast<char>('0' + (number % 10));
    number /= 10;
    if (number == 0) {
      break;
    }
  }
  WriteStderr(std::string_view(digits.data(), digits.size()).substr(first));
}

// Writes the line of a broken assertion, `what` and `why` of the code at
// `where`, with the text of its `condition` unless empty, and ends the
// process with abort(). Declared nonblocking, as the hot path's functions
// are (docs/adr/0003-no-allocations-on-the-hot-path.md), so that
// UMBRA_DEBUG_ASSERT may stand in them: the stdio it calls may block,
// but only as the process ends, past any real-time guarantee. That makes
// it an exception of the kind that ADR allows, marked for the
// RealtimeSanitizer as well as for clang, so that the line written is the
// invariant's, not RTSan's report of the first fwrite.
[[noreturn]] inline void Abort(std::string_view what, std::string_view why,
                               std::string_view condition,
                               std::source_location where)
    [[clang::nonblocking]] {
#pragma clang diagnostic push
  // Its stdio calls block, which the process ending makes harmless: see
  // above.
#pragma clang diagnostic ignored "-Wfunction-effects"
#if __has_feature(realtime_sanitizer)
  // Off for this thread until the process ends here: the disabler's
  // destructor, which would turn RTSan back on, never runs. RTSan still checks
  // the other threads, whose report may come first, as another thread's broken
  // invariant may (see above).
  const __rtsan::ScopedDisabler rtsan_off;
#endif
  WriteStderr("fatal: ");
  WriteStderr(what);
  WriteStderr(why);
  if (!condition.empty()) {
    WriteStderr(" (");
    WriteStderr(condition);
    WriteStderr(")");
  }
  WriteStderr(", at ");
  WriteStderr(where.file_name());
  WriteStderr(":");
  WriteDecimal(where.line());
  WriteStderr(" in ");
  WriteStderr(where.function_name());
  WriteStderr("\n");
  // abort() without <cstdlib>, whose POSIX types would reach every file
  // that includes this header as if they came from it.
  __builtin_abort();
#pragma clang diagnostic pop
}

}  // namespace umbra::core::safety_internal

UMBRA_ASSUME_NONNULL_END

// NOLINTBEGIN(cppcoreguidelines-macro-usage): an assertion names its
// condition's text and its caller's line, and the debug one must not
// evaluate its condition in Release, which a function cannot do.

// Checks `condition`, an invariant no type expresses, in every build;
// `why`, a string literal, says why it always holds. Not on the hot path:
// use UMBRA_DEBUG_ASSERT there.
//
// In single-source code compiled for a GPU
// (include/umbra/core/single_source.h), nvcc's device pass, a kernel has
// neither stderr nor abort(): a broken assertion traps, which ends the kernel
// with an error its launch returns to the host, without its line.
#ifdef __CUDA_ARCH__
#define UMBRA_ASSERT(condition, why) ((condition) ? void() : __trap())
#else
#define UMBRA_ASSERT(condition, why)                        \
  ((condition) ? void()                                     \
               : ::umbra::core::safety_internal::Abort(     \
                     "invariant broken: ", why, #condition, \
                     std::source_location::current()))
#endif

// UMBRA_ASSERT for the hot path, whose cost a Release build cannot pay
// (docs/adr/0003-no-allocations-on-the-hot-path.md): in Release, its
// condition is type-checked but never evaluated, and nothing is checked.
// It may stand in a nonblocking function.
//
// The Release form names its operands only in decltype, never in a branch
// left untaken: nvcc's front end takes the std::source_location::current()
// of such a branch, a consteval call, to make every constexpr function that
// holds the assertion consteval too, and a call that is not a constant
// expression then fails to compile.
#ifdef NDEBUG
#define UMBRA_DEBUG_ASSERT(condition, why)                           \
  static_cast<void>(sizeof(decltype(static_cast<bool>(condition))) + \
                    sizeof(decltype(std::string_view(why))))
#else
#define UMBRA_DEBUG_ASSERT(condition, why) UMBRA_ASSERT(condition, why)
#endif

// The contract of a public function of a rendering module, for what no type
// expresses: UMBRA_EXPECTS, on entry, a precondition, what its caller owes
// it; UMBRA_ENSURES, before it returns, a postcondition, what it owes its
// caller. `why`, a string literal, says why the condition holds. What a
// contract states, and what it does not, is in CONTRIBUTING.md, "Contracts".
//
// Each is an UMBRA_DEBUG_ASSERT, checked in debug and sanitizer builds and
// free in Release, whose line says which side broke the contract:
//
//   fatal: invariant broken: precondition: <why> (<condition>), at ...
#define UMBRA_EXPECTS(condition, why) \
  UMBRA_DEBUG_ASSERT(condition, "precondition: " why)
// See UMBRA_EXPECTS.
#define UMBRA_ENSURES(condition, why) \
  UMBRA_DEBUG_ASSERT(condition, "postcondition: " why)

// Marks the end of an exhaustive switch, which no value reaches; `why`, a
// string literal, says why. Reached, it ends the process as a broken
// UMBRA_ASSERT does, in every build.
#define UMBRA_UNREACHABLE(why)                                    \
  ::umbra::core::safety_internal::Abort("unreachable: ", why, "", \
                                        std::source_location::current())

// NOLINTEND(cppcoreguidelines-macro-usage)
