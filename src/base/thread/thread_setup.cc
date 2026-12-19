// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file configures and names the calling thread, as
// include/umbra/base/thread/thread_setup.h describes. It sets the floating
// point first, then the alternate signal stack, then the name. The name goes
// through pthread_setname_np(3), which writes /proc/self/task/<tid>/comm.
//
// An observer (tbb::task_scheduler_observer) of the main thread's implicit
// arena names the oneTBB pool threads. oneTBB calls the observer on each
// thread as it enters the arena. The observer names a pool thread the first
// time it enters.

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

// Names the oneTBB pool threads that enter the arena it observes.
class WorkerNames final : public tbb::task_scheduler_observer {
 public:
  // Starts observing the arena of the calling thread.
  WorkerNames() { observe(true); }

  // NOLINTNEXTLINE(umbra-bool-parameter): oneTBB's interface.
  void on_scheduler_entry(bool is_worker) override {
    if (is_worker) {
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

void NameThreadPoolWorkers() {
  // The observer is never destroyed. It observes for the rest of the
  // process. A destructor run at exit would stop observing after oneTBB
  // may have shut its scheduler down.
  // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): above.
  [[maybe_unused]] static const WorkerNames* const kWorkerNames =
      new WorkerNames();
}

}  // namespace umbra::base::thread
