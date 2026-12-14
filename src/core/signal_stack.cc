// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Gives the calling thread its alternate signal stack, as
// include/umbra/core/signal_stack.h describes:
//
// 1. Leave a thread that has one already as it is: a sanitizer's runtime,
//    say, gives each thread its own.
// 2. Map the stack with a guard page below it, made inaccessible, so that
//    an overflow of the handler itself faults instead of writing over the
//    memory below.
// 3. Make it the thread's alternate stack (sigaltstack(2)). As the thread
//    ends, disable it and unmap it, in that order, so that no signal is
//    delivered onto unmapped memory.

#include "umbra/core/signal_stack.h"

// sigaltstack, stack_t and SS_DISABLE are POSIX's, which <csignal> does not
// declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include <bit>
#include <cstddef>
#include <cstdint>

#include "umbra/core/safety.h"

namespace umbra::core {
namespace {

// The size of each thread's alternate stack: a crash report's frames, the
// unwinder's cursor and dladdr, with room to spare.
constexpr std::size_t kSignalStackSize = std::size_t{64} * 1024;

// The calling thread's alternate stack, mapped with a guard page below it
// as the thread first configures it, unless the thread has one already,
// and unmapped when the thread ends.
// NOLINTBEGIN(misc-include-cleaner): glibc's <signal.h> declares stack_t
// through an internal header.
class SignalStack {
 public:
  SignalStack() {
    stack_t current{};
    if (sigaltstack(nullptr, &current) != 0 ||
        (static_cast<unsigned>(current.ss_flags) & SS_DISABLE) == 0) {
      return;
    }
    void* const mapping = mmap(nullptr, Size(), PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (mapping == MAP_FAILED) {
      return;
    }
    mprotect(mapping, Page(), PROT_NONE);
    const auto base = std::bit_cast<std::uintptr_t>(mapping) + Page();
    const stack_t stack{
        .ss_sp = std::bit_cast<void*>(base),
        .ss_flags = 0,
        .ss_size = kSignalStackSize,
    };
    if (sigaltstack(&stack, nullptr) != 0) {
      munmap(mapping, Size());
      return;
    }
    mapping_ = mapping;
  }

  SignalStack(const SignalStack&) = delete;
  SignalStack& operator=(const SignalStack&) = delete;
  SignalStack(SignalStack&&) = delete;
  SignalStack& operator=(SignalStack&&) = delete;

  ~SignalStack() {
    if (mapping_ == nullptr) {
      return;
    }
    const stack_t disabled{
        .ss_sp = nullptr,
        .ss_flags = SS_DISABLE,
        .ss_size = 0,
    };
    sigaltstack(&disabled, nullptr);
    munmap(mapping_, Size());
  }

 private:
  // The size of a page, the guard's.
  static std::size_t Page() {
    return static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
  }
  // The size of the mapping: the guard page and the stack.
  static std::size_t Size() { return Page() + kSignalStackSize; }

  // The mapping, or null when the thread kept another stack or none could
  // be mapped.
  void* UMBRA_NULLABLE mapping_ = nullptr;
};
// NOLINTEND(misc-include-cleaner)

}  // namespace

void ConfigureThreadSignalStack() {
  // Constructed on the thread's first call, destroyed as it ends.
  thread_local const SignalStack kStack;
}

}  // namespace umbra::core
