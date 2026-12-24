// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a thread gets its alternate signal stack, and gives it back.
// include/umbra/base/thread/signal_stack.h explains what the stack is for.
//
// 1. Ask the kernel whether the thread has such a stack already. If it does,
//    leave it. A sanitizer's runtime, for one, gives each thread its own.
// 2. Ask the kernel for memory: the stack, and one page more below it.
// 3. Forbid all access to that page. It is the guard. If the handler itself
//    overflows this stack, it stops there, instead of writing over the memory
//    below.
// 4. Tell the kernel to run the thread's signal handlers on the stack
//    (sigaltstack(2)).
// 5. As the thread ends, take the stack away from the kernel first, and free
//    the memory after. In the other order, a signal between the two would run
//    its handler on memory that is gone.

#include "umbra/base/thread/signal_stack.h"

// sigaltstack, stack_t and SS_DISABLE are POSIX's. <csignal> does not
// declare them.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include <bit>
#include <cstddef>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::thread {
namespace {

// The size of each thread's alternate stack. It holds a crash report's
// frames, the unwinder's cursor and dladdr, with room to spare.
constexpr quantity::Bytes kSignalStackSize = 64U * quantity::kKiB;

// The calling thread's alternate stack. Making the object gives the thread the
// stack, unless it has one already. Destroying the object, as the thread ends,
// takes it back.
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
        .ss_size = kSignalStackSize.Value(),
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
  // The size of a page, in bytes: the smallest piece of memory that the kernel
  // can forbid access to. The guard is one page.
  static std::size_t Page() {
    return static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
  }
  // The size of the mapping, in bytes: the guard page and the stack.
  static std::size_t Size() { return Page() + kSignalStackSize.Value(); }

  // The start of the memory, where the guard page lies. It is null when the
  // thread kept another stack, or when the kernel gave none.
  void* UMBRA_NULLABLE mapping_ = nullptr;
};
// NOLINTEND(misc-include-cleaner)

}  // namespace

void ConfigureThreadSignalStack() {
  // The stack is constructed on the thread's first call, and destroyed as
  // the thread ends.
  thread_local const SignalStack kStack;
}

}  // namespace umbra::base::thread
