// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a thread is set up and named.
// include/umbra/base/thread/thread_setup.h explains why.
//
// A thread of umbra's:
//
// 1. Set how it treats numbers very close to zero.
// 2. Give it its alternate signal stack.
// 3. Name it, when the caller gives a name. pthread_setname_np(3) hands the
//    name to the kernel, which shows it in /proc/self/task/<tid>/comm.
//
// A thread of oneTBB's pool. oneTBB starts these threads itself, so umbra has
// no first line of theirs in which to set them up. But oneTBB takes an observer
// (tbb::task_scheduler_observer): an object whose function it calls on each
// thread that enters an arena, a group of threads that works together. umbra's
// observer watches the arena of the main thread. It sets up each pool thread
// that enters, and names it the first time.

#include "umbra/base/thread/thread_setup.h"

#include <oneapi/tbb/task_scheduler_observer.h>
#include <pthread.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <format>
#include <string_view>

#include "umbra/base/thread/floating_point.h"
#include "umbra/base/thread/signal_stack.h"

namespace umbra::base::thread {
namespace {

// The longest name Linux keeps for a thread, in bytes, without the
// terminating null.
constexpr std::size_t kMaxNameSize = 15;

// Names the calling thread `name`, cut to kMaxNameSize bytes.
void NameThread(std::string_view name) {
  std::array<char, kMaxNameSize + 1> text{};
  std::ranges::copy(name.substr(0, kMaxNameSize), text.begin());
  // A name that cannot be set leaves the thread as it was. Nothing umbra
  // does depends on the name.
  static_cast<void>(pthread_setname_np(pthread_self(), text.data()));
}

// The observer that sets up and names the oneTBB pool threads as they enter an
// arena. The thread whose arena it is enters too, and is left as it is: it set
// itself up as it started.
class WorkerSetup final : public tbb::task_scheduler_observer {
 public:
  // Starts observing the arena of the calling thread.
  WorkerSetup() { observe(true); }

  // NOLINTNEXTLINE(custom-umbra-bool-parameter): oneTBB's interface.
  void on_scheduler_entry(bool is_worker) override {
    if (is_worker) {
      ConfigureThread();
      NameThreadPoolWorker();
    }
  }
};

}  // namespace

void ConfigureThread() {
  ConfigureThreadFloatingPoint();
  ConfigureThreadSignalStack();
}

void ConfigureThread(std::string_view name) {
  ConfigureThread();
  NameThread(name);
}

void NameThreadPoolWorker() {
  thread_local bool named = false;
  if (named) {
    return;
  }
  named = true;
  static std::atomic<int> next{0};
  NameThread(std::format("tbb-worker-{}",
                         next.fetch_add(1, std::memory_order_relaxed)));
}

void ConfigureThreadPoolWorkers() {
  // The observer is never destroyed. It observes until the process ends. A
  // destructor would run as the process exits, and tell oneTBB to stop
  // observing when oneTBB may already have shut down.
  // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): above.
  [[maybe_unused]] static const WorkerSetup* const kWorkerSetup =
      new WorkerSetup();
}

}  // namespace umbra::base::thread
