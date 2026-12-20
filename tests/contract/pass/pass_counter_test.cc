// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the counter that devices take their sample passes from
// (include/umbra/contract/pass/pass_counter.h), over a feed. The test
// checks one property: a device that fails to hand its film over before a
// wait renders no batch it takes after, and that batch goes back to the
// feed. So no pass a failed device took is held for good.

#include "umbra/contract/pass/pass_counter.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <expected>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/batch_size.h"
#include "umbra/contract/pass/pass_feed.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::PassCount;
using base::quantity::PassIndex;
using base::quantity::SampleCount;
using film::PassBatch;

// The passes [first, end), as a batch.
PassBatch Passes(std::uint32_t first, std::uint32_t end) {
  return {.first = PassIndex(first), .end = PassIndex(end)};
}

// A feed that takes lost passes back, as a render node's does. Its one
// block comes while its device hands its film over before a wait.
class TakingBackFeed final : public PassFeed {
 public:
  film::PassBatch Take(PassCount /*size*/) override { return {}; }

  film::PassBatch TakeOrIdle(PassCount /*size*/, FeedIdle& idle) override {
    if (given_) {
      return {};
    }
    idle.BeforeWait();
    given_ = true;
    return Passes(0, 4);
  }

  [[nodiscard]] bool CanTakeBack() const override { return true; }

  void Lost(const film::LostPasses& lost) override { lost_.push_back(lost); }

  // The passes lost, in the order they came back.
  [[nodiscard]] const std::vector<film::LostPasses>& lost() const {
    return lost_;
  }

 private:
  bool given_ = false;
  std::vector<film::LostPasses> lost_;
};

// A device whose hand-over fails before a wait renders no batch it takes
// after. That batch goes back to the feed, none of it finished.
TEST(PassCounterTest, ABatchTakenAfterAFailedHandOverGoesBack) {
  TakingBackFeed feed;
  PassCounter passes(SampleCount(16), feed);
  BatchLog log;
  std::vector<PassBatch> rendered;

  const auto result = passes.ForEachBatch(
      BatchSize::Fixed(PassCount(2)), log,
      [&rendered](PassBatch batch) -> std::expected<void, base::core::Error> {
        rendered.push_back(batch);
        return {};
      },
      []() -> std::expected<void, base::core::Error> {
        return std::unexpected(base::core::Error(
            base::core::ErrorCode::kUnavailable, "the copy failed"));
      });

  ASSERT_FALSE(result.has_value());
  EXPECT_TRUE(rendered.empty());
  ASSERT_EQ(feed.lost().size(), 1U);
  EXPECT_EQ(feed.lost().front().ranges, film::PassRanges{Passes(0, 4)});
  EXPECT_EQ(feed.lost().front().finished, PassCount());
}

}  // namespace
}  // namespace umbra::contract::pass
