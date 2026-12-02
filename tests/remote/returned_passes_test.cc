// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the returned passes a coordinator keeps beside a product's
// counter (see include/umbra/remote/returned_passes.h). Blocks taken for
// workers may come back as returned ranges, until a film holding their
// passes is taken in: they are handed out again before new passes, and the
// coordinator's own devices take from them once the counter has no new
// pass. A device that finds none returned takes
// nothing and leaves the product without waiting for the blocks the workers
// hold, and takes what they return when it comes back. So a pass handed
// back is neither lost nor rendered twice, which is what a distributed
// render needs to merge every pass exactly once.

#include "umbra/remote/returned_passes.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/core/bell.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"

namespace umbra::remote {
namespace {

using device::BatchLog;
using device::PassBatch;
using device::PassCounter;

// The batches a loop took, each as its first pass and the pass after its
// last.
using Batches = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

// The batches of `size` a device's loop over `passes` takes.
Batches TakeAll(PassCounter& passes, std::uint32_t size) {
  Batches batches;
  BatchLog unrecorded;
  const std::expected<void, std::string> rendered =
      passes.ForEachBatch(size, unrecorded, [&](PassBatch batch) {
        batches.emplace_back(batch.first, batch.end);
        return std::expected<void, std::string>();
      });
  EXPECT_TRUE(rendered.has_value());
  return batches;
}

// The returned passes of a counter, with the wait they wake, which no test
// waits on: the coordinator's side as the tests play it.
struct Coordinator {
  // The counter of `samples` passes, which the returned passes follow.
  explicit Coordinator(std::uint32_t samples) : passes(samples) {}

  // The product's counter.
  PassCounter passes;
  // The lock of the wait the devices wake.
  std::mutex woken_mutex;
  // The wait the devices wake.
  std::condition_variable_any woken;
  // What a return rings, which a device of the coordinator's waiting for
  // its next frame waits on.
  core::Bell returns;
  // The returned passes of `passes`, which keeps them; never null.
  ReturnedPasses* returned = &passes.ContinueWith(
      std::make_unique<ReturnedPasses>(passes, woken_mutex, woken, returns));
};

// A block taken for a worker and partly returned: the next block is the
// returned range, before any new pass, cut at the size asked for.
TEST(ReturnedPassesTest, HandsOutAReturnedRangeBeforeNewPasses) {
  Coordinator coordinator(10);
  ReturnedPasses& passes = *coordinator.returned;
  const PassBatch block = passes.TakeBlock(4);
  ASSERT_EQ(block.first, 0U);
  ASSERT_EQ(block.end, 4U);
  passes.Count(1);
  passes.Return({.first = 1, .end = 4});

  const PassBatch first = passes.TakeBlock(2);
  const PassBatch second = passes.TakeBlock(5);
  const PassBatch third = passes.TakeBlock(5);

  EXPECT_EQ(std::pair(first.first, first.end), std::pair(1U, 3U));
  EXPECT_EQ(std::pair(second.first, second.end), std::pair(3U, 4U));
  EXPECT_EQ(std::pair(third.first, third.end), std::pair(4U, 9U));
}

// A device of the coordinator's that has left the product waits for its
// next frame on a bell, which must ring whatever path returns passes: a
// leave, a loss, or a film that never came. A return of passes rings it, a
// return of none does not.
TEST(ReturnedPassesTest, ARangeReturnedRingsTheBell) {
  Coordinator coordinator(10);
  ReturnedPasses& passes = *coordinator.returned;
  static_cast<void>(passes.TakeBlock(4));
  const std::uint32_t before = coordinator.returns.rings();

  passes.Return({.first = 4, .end = 4});
  const std::uint32_t after_none = coordinator.returns.rings();
  passes.Return({.first = 1, .end = 4});

  EXPECT_EQ(after_none, before);
  EXPECT_NE(coordinator.returns.rings(), after_none);
  EXPECT_TRUE(passes.HasReturned());
}

// Every pass is taken once every pass of the counter is taken, none is
// returned and every pass held is reported taken; the passes are spent only
// once, besides, the films holding them are taken in: a pass reported
// taken may still come back, with a worker that fails before its film
// arrives.
TEST(ReturnedPassesTest, IsSpentOnlyOnceEveryFilmIsIn) {
  Coordinator coordinator(4);
  ReturnedPasses& passes = *coordinator.returned;
  static_cast<void>(passes.TakeBlock(4));
  EXPECT_FALSE(passes.IsAllReported());
  EXPECT_FALSE(passes.IsSpent());

  passes.Count(2);
  passes.Return({.first = 2, .end = 4});
  EXPECT_FALSE(passes.IsAllReported());

  static_cast<void>(passes.TakeBlock(4));
  passes.Count(2);
  EXPECT_TRUE(passes.IsAllReported());
  EXPECT_FALSE(passes.IsSpent());

  passes.Release(2);
  EXPECT_FALSE(passes.IsSpent());
  passes.Release(2);
  EXPECT_TRUE(passes.IsSpent());
}

// A stopped counter hands out nothing more, so its passes are spent at
// once, whatever blocks are held: a suspend does not wait for the films.
TEST(ReturnedPassesTest, IsSpentOnceStoppedWhateverIsHeld) {
  Coordinator coordinator(8);
  ReturnedPasses& passes = *coordinator.returned;
  static_cast<void>(passes.TakeBlock(4));
  passes.Count(2);

  coordinator.passes.Stop();

  EXPECT_TRUE(passes.IsAllReported());
  EXPECT_TRUE(passes.IsSpent());
  EXPECT_TRUE(passes.TakeBlock(4).IsEmpty());
}

// A worker that reported its block taken fails before its film arrives:
// the passes are not spent, so they come back, for a device of the
// coordinator to render once more.
TEST(ReturnedPassesTest, PassesReportedTakenComeBackWithoutTheirFilm) {
  Coordinator coordinator(6);
  ReturnedPasses& passes = *coordinator.returned;
  static_cast<void>(passes.TakeBlock(6));
  passes.Count(6);
  ASSERT_TRUE(passes.IsAllReported());

  passes.Uncount(6);
  passes.Return({.first = 0, .end = 6});
  const Batches again = TakeAll(coordinator.passes, 4);

  EXPECT_EQ(again, (Batches{{0, 4}, {4, 6}}));
  EXPECT_TRUE(passes.IsSpent());
}

// A device of the coordinator that finds every pass of the counter taken
// takes none while a worker holds a block, without waiting for it, and
// renders what the worker returns of it when it comes back.
TEST(ReturnedPassesTest, ADeviceRendersWhatAWorkerReturnsAfterTheLastPass) {
  Coordinator coordinator(8);
  ReturnedPasses& passes = *coordinator.returned;
  static_cast<void>(passes.TakeBlock(8));

  const Batches while_held = TakeAll(coordinator.passes, 2);
  passes.Count(3);
  passes.Return({.first = 3, .end = 8});
  passes.Release(3);
  const Batches once_returned = TakeAll(coordinator.passes, 2);

  EXPECT_TRUE(while_held.empty());
  EXPECT_EQ(once_returned, (Batches{{3, 5}, {5, 7}, {7, 8}}));
  EXPECT_TRUE(passes.IsSpent());
}

// Workers that take blocks, one of which leaves after rendering part of
// its blocks and returns the rest, while two devices of the coordinator take
// batches: every pass is rendered exactly once, by somebody.
TEST(ReturnedPassesTest, LosesNoReturnedPassAndRendersNoneTwice) {
  constexpr std::uint32_t kSamples = 997;
  Coordinator coordinator(kSamples);
  ReturnedPasses& passes = *coordinator.returned;
  std::vector<int> rendered(kSamples);
  std::mutex mutex;
  const auto render = [&](PassBatch batch) {
    const std::scoped_lock lock(mutex);
    for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
      ++rendered.at(pass);
    }
  };
  // Whether a worker of the test stays to the end or leaves.
  enum class Stay : std::uint8_t {
    // It renders whole blocks until the passes are spent.
    kToTheEnd,
    // It renders 3 passes of its fourth block, then returns the rest of it
    // with the block it holds next.
    kUntilItLeaves,
  };
  const auto worker = [&](Stay stay) {
    for (int blocks = 0; !passes.IsSpent(); ++blocks) {
      const PassBatch block = passes.TakeBlock(11);
      if (block.IsEmpty()) {
        std::this_thread::yield();
        continue;
      }
      if (stay == Stay::kUntilItLeaves && blocks == 3) {
        const PassBatch next = passes.TakeBlock(11);
        const std::uint32_t done = std::min(block.size(), 3U);
        render({.first = block.first, .end = block.first + done});
        passes.Count(done);
        passes.Return({.first = block.first + done, .end = block.end});
        passes.Return(next);
        passes.Release(done);
        return;
      }
      render(block);
      passes.Count(block.size());
      passes.Release(block.size());
    }
  };
  const auto device = [&](std::uint32_t size) {
    BatchLog unrecorded;
    const std::expected<void, std::string> done =
        coordinator.passes.ForEachBatch(size, unrecorded, [&](PassBatch batch) {
          render(batch);
          return std::expected<void, std::string>();
        });
    EXPECT_TRUE(done.has_value());
  };

  {
    const std::jthread leaving([&] { worker(Stay::kUntilItLeaves); });
    const std::jthread staying([&] { worker(Stay::kToTheEnd); });
    const std::jthread first([&] { device(2); });
    const std::jthread second([&] { device(5); });
  }

  EXPECT_EQ(rendered, std::vector<int>(kSamples, 1));
}

}  // namespace
}  // namespace umbra::remote
