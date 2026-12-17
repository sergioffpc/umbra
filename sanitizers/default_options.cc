// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Default runtime options of the sanitizers. They are linked into every
// executable of a sanitizer build (see cmake/UmbraSanitizers.cmake). Each
// runtime calls its hook at startup. ASAN_OPTIONS, UBSAN_OPTIONS,
// TSAN_OPTIONS and RTSAN_OPTIONS in the environment override these defaults.
//
// Every runtime stops at the first error and aborts. So a test that triggers
// a report fails. Every runtime symbolizes its reports (file:line) with the
// toolchain's llvm-symbolizer. cmake/UmbraSanitizers.cmake defines
// UMBRA_LLVM_SYMBOLIZER, UMBRA_TSAN_SUPPRESSIONS and UMBRA_LSAN_SUPPRESSIONS
// as absolute paths.
//
// tbbbind. oneTBB opens tbbbind, the library that lists the NUMA nodes that a
// CPU device's arena binds to. oneTBB opens it with RTLD_DEEPBIND, which
// AddressSanitizer refuses. With that flag, the library would bind to its own
// copies of the functions that the sanitizer intercepts.
// TBB_ENABLE_SANITIZERS=1 makes oneTBB open tbbbind without the flag. So this
// file sets it before main, before any arena asks for the nodes. The file
// leaves it alone when the environment sets it already.

#include <sanitizer/asan_interface.h>
#include <sanitizer/lsan_interface.h>
#include <sanitizer/rtsan_interface.h>
#include <sanitizer/tsan_interface.h>
#include <sanitizer/ubsan_interface.h>

#include <cstdlib>

#define UMBRA_SANITIZER_COMMON_OPTIONS           \
  "halt_on_error=1:abort_on_error=1:symbolize=1" \
  ":external_symbolizer_path=" UMBRA_LLVM_SYMBOLIZER

// The sanitizer interface headers above declare the hooks, and fix their
// names.

// AddressSanitizer and its LeakSanitizer. They also detect three more bugs:
// stack use after return, initialization-order bugs between translation
// units, and string functions that read past the terminator.
extern "C" const char* __asan_default_options() {
  return UMBRA_SANITIZER_COMMON_OPTIONS
      ":detect_leaks=1:detect_stack_use_after_return=1"
      ":check_initialization_order=1:strict_init_order=1"
      ":strict_string_checks=1";
}

// LeakSanitizer, which AddressSanitizer runs at exit. It reads the justified
// suppressions of leaks in uninstrumented libraries. LSAN_OPTIONS overrides
// them.
extern "C" const char* __lsan_default_options() {
  return "suppressions=" UMBRA_LSAN_SUPPRESSIONS;
}

// UndefinedBehaviorSanitizer: print the stack of every report.
extern "C" const char* __ubsan_default_options() {
  return UMBRA_SANITIZER_COMMON_OPTIONS ":print_stacktrace=1";
}

// ThreadSanitizer. It reports both stacks of a lock-order inversion, and
// reads the justified suppressions of uninstrumented libraries.
extern "C" const char* __tsan_default_options() {
  return UMBRA_SANITIZER_COMMON_OPTIONS
      ":second_deadlock_stack=1:suppressions=" UMBRA_TSAN_SUPPRESSIONS;
}

// RealtimeSanitizer: its interface header does not declare its hook.
extern "C" const char* __rtsan_default_options();

// RealtimeSanitizer: the common options. It aborts at its first report.
extern "C" const char* __rtsan_default_options() {
  return UMBRA_SANITIZER_COMMON_OPTIONS;
}

namespace {

// Sets TBB_ENABLE_SANITIZERS=1 at startup, on the only thread.
[[gnu::constructor]] void EnableTbbUnderSanitizers() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): runs before main, on one thread.
  setenv("TBB_ENABLE_SANITIZERS", "1", 0);
}

}  // namespace
