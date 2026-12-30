// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests RunEveryThreadOn (include/umbra/base/machine/cpu_affinity.h), on the
// threads of the test's own process. Each test gives the process back the
// affinity that it had. It is right when:
// - every thread runs on the CPUs given, a thread that ran before the call and
//   one that starts after it, and the count of CPUs is theirs;
// - it refuses a list without a CPU.

#include "umbra/base/machine/cpu_affinity.h"

#include <gtest/gtest.h>
#include <pthread.h>
#include <sched.h>

#include <array>
#include <latch>
#include <thread>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/cpu_topology.h"

namespace umbra::base::machine {
namespace {

// The CPUs that `thread` may run on, in order.
std::vector<int> AffinityOf(pthread_t thread) {
  cpu_set_t set{};
  EXPECT_EQ(pthread_getaffinity_np(thread, sizeof(set), &set), 0);
  std::vector<int> cpus;
  for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
    // SAFETY: CPU_ISSET indexes the words of the set by `cpu`, which lies
    // below CPU_SETSIZE, the number of CPUs that the set holds.
    UMBRA_UNSAFE_BUFFER_BEGIN
    const bool is_set = CPU_ISSET(cpu, &set);
    UMBRA_UNSAFE_BUFFER_END
    if (is_set) {
      cpus.push_back(cpu);
    }
  }
  return cpus;
}

// Tests that give the process back its affinity as they end.
class RunEveryThreadOnTest : public ::testing::Test {
 protected:
  void SetUp() override { before_ = AffinityOf(pthread_self()); }

  void TearDown() override {
    const auto restored = RunEveryThreadOn(before_);
    EXPECT_TRUE(restored.has_value()) << restored.error().message();
  }

  // The CPUs that the process might run on as the test began.
  [[nodiscard]] const std::vector<int>& before() const { return before_; }

 private:
  // See before().
  std::vector<int> before_;
};

// The first CPU that the process may run on is given. A thread that waits
// through the call, the calling thread and a thread started after it all run
// on that CPU alone.
TEST_F(RunEveryThreadOnTest, EveryThreadRunsOnTheCpusGiven) {
  ASSERT_FALSE(before().empty());
  const std::array first{before().front()};
  std::latch pinned(1);
  std::vector<int> waiting;
  std::jthread waiter([&] {
    pinned.wait();
    waiting = AffinityOf(pthread_self());
  });

  const auto count = RunEveryThreadOn(first);
  pinned.count_down();
  waiter.join();
  std::vector<int> later;
  std::jthread([&] { later = AffinityOf(pthread_self()); }).join();

  ASSERT_TRUE(count.has_value()) << count.error().message();
  EXPECT_EQ(*count, CpuCount(1));
  const std::vector<int> expected(first.begin(), first.end());
  EXPECT_EQ(AffinityOf(pthread_self()), expected);
  EXPECT_EQ(waiting, expected);
  EXPECT_EQ(later, expected);
}

// A list without a CPU, empty or of numbers that no CPU has, is refused, and
// the affinity stays as it was.
TEST_F(RunEveryThreadOnTest, RefusesAListWithoutACpu) {
  const std::array<int, 2> no_cpu{-1, CPU_SETSIZE};

  const auto empty = RunEveryThreadOn({});
  const auto invalid = RunEveryThreadOn(no_cpu);

  ASSERT_FALSE(empty.has_value());
  EXPECT_EQ(empty.error().code(), core::ErrorCode::kInvalidArgument);
  ASSERT_FALSE(invalid.has_value());
  EXPECT_EQ(invalid.error().code(), core::ErrorCode::kInvalidArgument);
  EXPECT_EQ(AffinityOf(pthread_self()), before());
}

}  // namespace
}  // namespace umbra::base::machine
