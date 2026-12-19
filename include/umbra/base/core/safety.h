// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Safety annotation macros and run-time assertions.
//
// The macros give clang what its static analyses need: lifetimes,
// nullability, thread safety and buffer usage. The warnings of those
// analyses are errors (cmake/UmbraSafety.cmake).
//
// The assertions check at run time what no type and no analysis can see.
// These are the invariants between structures, and the contracts of the
// rendering code. A broken assertion ends the process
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

// Marks a parameter whose referent the return value may refer to. After a
// member function's parameter list, it marks `this`. Every function that
// returns a reference, pointer, span or view into `this` or a parameter
// carries it.
#define UMBRA_LIFETIMEBOUND [[clang::lifetimebound]]

// Marks a parameter whose referent `entity` stores. `entity` is a parameter
// name, or `global`. The referent must outlive `entity`.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage): wraps an attribute.
#define UMBRA_LIFETIME_CAPTURE_BY(entity) [[clang::lifetime_capture_by(entity)]]

// Marks a parameter of a member function whose referent the object stores.
// The referent must outlive the object.
#define UMBRA_LIFETIME_CAPTURE_BY_THIS [[clang::lifetime_capture_by_this]]

// Marks a class that owns the data it refers to, such as a container.
#define UMBRA_OWNER [[gsl::Owner]]

// Marks a class that refers to data owned elsewhere, such as a view or an
// iterator.
#define UMBRA_POINTER [[gsl::Pointer]]

// Nullability.

// These macros make every pointer declared between them non-null, unless
// it is marked UMBRA_NULLABLE. Every header wraps its declarations in them.
#define UMBRA_ASSUME_NONNULL_BEGIN _Pragma("clang assume_nonnull begin")
#define UMBRA_ASSUME_NONNULL_END _Pragma("clang assume_nonnull end")

// Marks a pointer that may be null: `int* UMBRA_NULLABLE p`.
#define UMBRA_NULLABLE _Nullable

// Thread safety.

// Marks a class as a capability, such as a lock. Diagnostics call it
// `name`.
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

// Marks a function that acquires the capabilities, or `this` when none is
// named.
#define UMBRA_ACQUIRE(...) __attribute__((acquire_capability(__VA_ARGS__)))

// Marks a function that releases the capabilities, or `this` when none is
// named.
#define UMBRA_RELEASE(...) __attribute__((release_capability(__VA_ARGS__)))

// Unsafe buffer usage.

// These macros enclose the only code where pointer arithmetic and raw
// indexing are allowed. A `// SAFETY:` comment right before them says why
// the access is sound.
#define UMBRA_UNSAFE_BUFFER_BEGIN _Pragma("clang unsafe_buffer_usage begin")
#define UMBRA_UNSAFE_BUFFER_END _Pragma("clang unsafe_buffer_usage end")

// Invariants.
//
// Some invariants no type expresses, and breaking one would corrupt state
// silently. The code asserts each such invariant where it lives. A sentence
// says why the invariant always holds:
//
//   UMBRA_ASSERT(condition, "why it always holds")
//
// CONTRIBUTING.md, "Invariants", gives the criterion. Input and failures of
// the system are not asserted. They stay std::expected.
//
// A broken assertion writes one line on stderr, then calls abort(). The
// crash report of apps/umbra/crash_report.h then adds the stack. The line
// has this shape, where <f> is the function that holds the assertion:
//
//   fatal: invariant broken: <why> (<condition>), at <file>:<line> in <f>
//
// The line goes straight to the C library's stderr, not through the log
// (include/umbra/base/diagnostic/log.h). There are three reasons:
//
// - An invariant may break while the log's own lock is held.
// - Some modules link no log, such as the GPU module and the bridges.
// - Nothing is formatted, so nothing is allocated.
//
// stderr is unbuffered. The line goes out in pieces, so two threads that
// break invariants at once may mix their lines. The first abort ends the
// process.

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::core::safety_internal {

// Writes `text` on stderr as it is. stderr is unbuffered, so the text is
// out before the abort that follows.
inline void WriteStderr(std::string_view text) {
  // SAFETY: fwrite reads text.size() bytes from text.data(), which the
  // view holds.
  UMBRA_UNSAFE_BUFFER_BEGIN
  // A write that fails leaves the abort that follows to say it.
  static_cast<void>(std::fwrite(text.data(), 1, text.size(), stderr));
  UMBRA_UNSAFE_BUFFER_END
}

// Writes `number`, a source line, in decimal on stderr. It uses no format,
// which may allocate. It converts by hand, because std::to_chars takes a
// pointer range, which needs an unsafe buffer region.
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

// Writes the line of a broken assertion, then ends the process with
// abort(). The line holds `what` and `why`, the text of `condition` unless
// it is empty, and the place `where`.
//
// Abort is declared nonblocking, as the hot path's functions are
// (docs/adr/0003-no-allocations-on-the-hot-path.md). UMBRA_DEBUG_ASSERT may
// thus stand in them. The stdio that Abort calls may block, but only as the
// process ends, past any real-time guarantee. That ADR allows this kind of
// exception. Abort marks it for the RealtimeSanitizer (RTSan) and for
// clang. The line written is then the invariant's, not RTSan's report of
// the first fwrite.
[[noreturn]] inline void Abort(std::string_view what, std::string_view why,
                               std::string_view condition,
                               std::source_location where)
    [[clang::nonblocking]] {
#pragma clang diagnostic push
  // The stdio calls block. The process ends, so that is harmless.
#pragma clang diagnostic ignored "-Wfunction-effects"
#if __has_feature(realtime_sanitizer)
  // Turns RTSan off for this thread until the process ends. The
  // disabler's destructor would turn RTSan back on, but it never runs.
  // RTSan still checks the other threads. Their report may come first, as
  // another thread's broken invariant may.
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
  // Calls abort() without <cstdlib>. <cstdlib> would bring its POSIX types
  // into every file that includes this header.
  __builtin_abort();
#pragma clang diagnostic pop
}

}  // namespace umbra::base::core::safety_internal

UMBRA_ASSUME_NONNULL_END

// NOLINTBEGIN(cppcoreguidelines-macro-usage): an assertion names its
// condition's text and its caller's line. The debug assertion must not
// evaluate its condition in Release. A function can do neither.

// Checks `condition`, an invariant no type expresses, in every build.
// `why`, a string literal, says why the invariant always holds. The hot
// path uses UMBRA_DEBUG_ASSERT instead.
//
// Single-source code can compile for a GPU, in nvcc's device pass
// (include/umbra/base/core/single_source.h). There a kernel has neither stderr
// nor abort(). A broken assertion traps instead. The trap ends the kernel
// with an error that its launch returns to the host. The error carries no
// line.
#ifdef __CUDA_ARCH__
#define UMBRA_ASSERT(condition, why) ((condition) ? void() : __trap())
#else
#define UMBRA_ASSERT(condition, why)                          \
  ((condition) ? void()                                       \
               : ::umbra::base::core::safety_internal::Abort( \
                     "invariant broken: ", why, #condition,   \
                     std::source_location::current()))
#endif

// Is UMBRA_ASSERT for the hot path, whose cost a Release build cannot pay
// (docs/adr/0003-no-allocations-on-the-hot-path.md). In Release, the
// condition is type-checked but never evaluated. It may stand in a
// nonblocking function.
//
// The Release form names its operands only in decltype. It never puts them
// in a branch left untaken. The reason is nvcc's front end. It sees the
// consteval call std::source_location::current() in such a branch. It
// then makes every constexpr function that holds the assertion consteval
// too. A call that is not a constant expression then fails to compile.
#ifdef NDEBUG
#define UMBRA_DEBUG_ASSERT(condition, why)                           \
  static_cast<void>(sizeof(decltype(static_cast<bool>(condition))) + \
                    sizeof(decltype(std::string_view(why))))
#else
#define UMBRA_DEBUG_ASSERT(condition, why) UMBRA_ASSERT(condition, why)
#endif

// These macros state the contract of a public function of a rendering module,
// for what no type expresses:
//
// - UMBRA_EXPECTS checks a precondition on entry: what the caller owes the
//   function.
// - UMBRA_ENSURES checks a postcondition before the function returns: what
//   the function owes its caller.
//
// `why`, a string literal, says why the condition holds. CONTRIBUTING.md,
// "Contracts", says what a contract states and what it does not.
//
// Each is an UMBRA_DEBUG_ASSERT. Debug and sanitizer builds check it, and
// Release pays nothing. Its line says which side broke the contract:
//
//   fatal: invariant broken: precondition: <why> (<condition>), at ...
#define UMBRA_EXPECTS(condition, why) \
  UMBRA_DEBUG_ASSERT(condition, "precondition: " why)
// See UMBRA_EXPECTS.
#define UMBRA_ENSURES(condition, why) \
  UMBRA_DEBUG_ASSERT(condition, "postcondition: " why)

// Marks the end of an exhaustive switch, which no value reaches. `why`, a
// string literal, says why. If a value reaches it, it ends the process as a
// broken UMBRA_ASSERT does, in every build.
#define UMBRA_UNREACHABLE(why)                                          \
  ::umbra::base::core::safety_internal::Abort("unreachable: ", why, "", \
                                              std::source_location::current())

// NOLINTEND(cppcoreguidelines-macro-usage)
