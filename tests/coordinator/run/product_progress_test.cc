// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the progress of a product frame on the coordinator node
// (include/umbra/coordinator/run/product_progress.h). The progress is the
// number of passes rendered so far, which the "Rendering <file>" line shows.
//
// A pass is known to be rendered in two ways. A render node's heartbeats, one
// every second, say how many passes it has finished. Its partial films, which
// usually come less often, bring the passes themselves. So the progress counts
// the passes folded, plus the passes that heartbeats report finished and no
// folded partial film holds yet. The same pass comes both ways, and must count
// once.
//
// The tests check six properties:
//
// 1. The progress advances with each heartbeat between two partial films.
// 2. A pass counts once, whether its heartbeat or its partial film comes first.
// 3. A lost render node's finished, unsent passes leave the count.
// 4. The finished passes that a failed device lost leave the count. The render
//    node's other passes stay.
// 5. The passes of a checkpoint count as folded, and are no render node's.
// 6. A count from a message that is too large to add stops the product's sum
//    at the most that its count holds.
//
// The file's static assertions check one more thing, as it compiles. A render
// node's id and a count of passes are both small whole numbers, and easy to
// swap by mistake. Each has a type of its own, so a call with the two swapped
// does not compile.

#include "umbra/coordinator/run/product_progress.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <type_traits>

#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::identity::RenderNodeId;
// The counts of the progress: passes of image tiles.
using PassCount = ::umbra::base::quantity::ImageTilePassTotal;
using ::umbra::base::quantity::PassIndex;

// Two render nodes of a run, by their ids.
constexpr RenderNodeId kNode1{1};
constexpr RenderNodeId kNode2{2};

// An image of one image tile, whose passes of image tiles are whole passes.
constexpr base::quantity::ImageTileCount kOneImageTile(1);

// A count of `passes` passes.
constexpr PassCount Passes(std::uint64_t passes) { return PassCount(passes); }

// Whether ProductProgress::Heard takes a `Node` and a `Passes`, in that order.
template <typename Node, typename Passes>
concept HearsWith = requires(ProductProgress progress, Node node,
                             Passes passes) { progress.Heard(node, passes); };

// A heartbeat names its render node by id, then its count of passes.
static_assert(HearsWith<RenderNodeId, PassCount>);
// The two swapped do not compile.
static_assert(!HearsWith<PassCount, RenderNodeId>);
// A pass's index is not a count of passes.
static_assert(!HearsWith<RenderNodeId, PassIndex>);
// A frame is no render node.
static_assert(!HearsWith<base::quantity::FrameIndex, PassCount>);
// Raw numbers are neither.
static_assert(!HearsWith<std::uint32_t, std::uint32_t>);
// A checkpoint's passes come with no render node.
static_assert(std::is_invocable_v<decltype(&ProductProgress::Resumed),
                                  ProductProgress&, PassCount>);
static_assert(!std::is_invocable_v<decltype(&ProductProgress::Resumed),
                                   ProductProgress&, RenderNodeId, PassCount>);

// The line shows the whole passes of the image. Over an image of 4 image
// tiles, 6 passes of image tiles finished make 1 pass, and 8 make 2. A film of
// a zone of 2 image tiles through 3 passes folds 6 of them.
TEST(ProductProgressTest, ShowsTheWholePassesOfTheImage) {
  base::diagnostic::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(base::quantity::ImageTileCount(4), &phase);
  progress.Heard(kNode1, Passes(6));
  EXPECT_EQ(phase.Work(), 1U);
  progress.Heard(kNode1, Passes(8));
  EXPECT_EQ(phase.Work(), 2U);
  progress.Folded(kNode1, Passes(6));
  EXPECT_EQ(phase.Work(), 2U);
  progress.Heard(kNode1, Passes(12));
  EXPECT_EQ(phase.Work(), 3U);
  static_cast<void>(phase.Finish());
}

// The progress advances with each heartbeat between two partial films. A
// heartbeat of 2 finished passes counts 2 before any partial film folds. When a
// partial film then brings passes already counted, the progress stays.
TEST(ProductProgressTest, AdvancesWithHeartbeatsBetweenFilms) {
  base::diagnostic::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(kOneImageTile, &phase);
  EXPECT_EQ(phase.Work(), 0U);
  progress.Heard(kNode1, Passes(2));
  EXPECT_EQ(phase.Work(), 2U);
  progress.Heard(kNode1, Passes(4));
  EXPECT_EQ(phase.Work(), 4U);
  // A partial film folds 3 of the 4 passes. The fourth is finished and
  // still unsent.
  progress.Folded(kNode1, Passes(3));
  EXPECT_EQ(phase.Work(), 4U);
  progress.Heard(kNode1, Passes(6));
  EXPECT_EQ(phase.Work(), 6U);
  progress.Folded(kNode1, Passes(3));
  EXPECT_EQ(phase.Work(), 6U);
  static_cast<void>(phase.Finish());
}

// A pass counts once, whether its heartbeat or its partial film comes
// first. Render node 1 sends its partial film first, render node 2 its
// heartbeat.
TEST(ProductProgressTest, CountsAPassOnceWhicheverComesFirst) {
  base::diagnostic::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(kOneImageTile, &phase);
  // The partial film arrives before the heartbeat that reports its passes.
  progress.Folded(kNode1, Passes(3));
  EXPECT_EQ(phase.Work(), 3U);
  progress.Heard(kNode1, Passes(2));
  EXPECT_EQ(phase.Work(), 3U);
  progress.Heard(kNode1, Passes(5));
  EXPECT_EQ(phase.Work(), 5U);
  // A second render node sends its partial film after its heartbeat.
  progress.Heard(kNode2, Passes(3));
  EXPECT_EQ(phase.Work(), 8U);
  progress.Folded(kNode2, Passes(3));
  EXPECT_EQ(phase.Work(), 8U);
  static_cast<void>(phase.Finish());
}

// The finished passes that a failed device of render node 1 lost leave the
// count. The render node renders on. Another device renders the lost passes
// again, and they count again.
TEST(ProductProgressTest, TakesTheFinishedPassesADeviceLostOff) {
  base::diagnostic::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(kOneImageTile, &phase);
  progress.Heard(kNode1, Passes(6));
  progress.Folded(kNode1, Passes(2));
  EXPECT_EQ(phase.Work(), 6U);
  // A device lost 3 finished passes with its film.
  progress.Dropped(kNode1, Passes(3));
  EXPECT_EQ(phase.Work(), 3U);
  // Another device renders them again. The render node's own count never goes
  // back: it still includes the 3 lost, and is now 9. The progress leaves those
  // 3 out, and is 6.
  progress.Heard(kNode1, Passes(9));
  EXPECT_EQ(phase.Work(), 6U);
  progress.Folded(kNode1, Passes(4));
  EXPECT_EQ(phase.Work(), 6U);
  static_cast<void>(phase.Finish());
}

// A lost render node's finished, unsent passes leave the count. Its folded
// passes stay.
TEST(ProductProgressTest, TakesALostRenderNodesUnsentPassesOff) {
  base::diagnostic::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(kOneImageTile, &phase);
  progress.Heard(kNode1, Passes(4));
  progress.Folded(kNode1, Passes(2));
  progress.Heard(kNode2, Passes(1));
  EXPECT_EQ(phase.Work(), 5U);
  // Render node 1 is lost with 2 finished passes unsent. The 2 folded
  // passes stay.
  progress.Lost(kNode1);
  EXPECT_EQ(phase.Work(), 3U);
  // A late heartbeat of the lost render node counts nothing.
  progress.Heard(kNode1, Passes(6));
  EXPECT_EQ(phase.Work(), 3U);
  // Render node 2 renders the lost passes again, and they count again.
  progress.Heard(kNode2, Passes(3));
  EXPECT_EQ(phase.Work(), 5U);
  static_cast<void>(phase.Finish());
}

// The passes of the checkpoint a product frame resumes from count as
// folded, and are no render node's. Each render node's passes count whole
// on top of them, and a lost render node takes none of them off. The phase
// knows them as an earlier run's work, which its rate leaves out.
TEST(ProductProgressTest, CountsACheckpointsPassesAsNoRenderNodes) {
  base::diagnostic::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(kOneImageTile, &phase);
  progress.Resumed(Passes(5));
  EXPECT_EQ(phase.Work(), 5U);
  EXPECT_EQ(phase.DoneSinceStart(), 0U);
  // Render node 1 finishes 2 passes of its own, then sends them.
  progress.Heard(kNode1, Passes(2));
  EXPECT_EQ(phase.Work(), 7U);
  EXPECT_EQ(phase.DoneSinceStart(), 2U);
  progress.Folded(kNode1, Passes(2));
  EXPECT_EQ(phase.Work(), 7U);
  // Render node 2 is lost with 3 finished passes unsent. Only they leave.
  progress.Heard(kNode2, Passes(3));
  EXPECT_EQ(phase.Work(), 10U);
  progress.Lost(kNode2);
  EXPECT_EQ(phase.Work(), 7U);
  // The id of no render node holds none of the checkpoint's passes: a
  // heartbeat under it counts whole.
  progress.Heard(base::identity::kNoRenderNode, Passes(1));
  EXPECT_EQ(phase.Work(), 8U);
  static_cast<void>(phase.Finish());
}

// A heartbeat and a loss are messages, so their counts may be any number.
// The total of passes of image tiles (base::quantity::ImageTilePassTotal) has
// 64 bits, and holds at most 18446744073709551615. A sum that needs more would
// wrap to a small number, and the progress would fall. Each of the product's
// sums stops at the most that the total holds instead.
//
// Render node 2 has 3 passes folded. Render node 1 then says that it finished
// the most that the total holds. With the 3 folded that is more, and the
// progress stops there. A device of render node 1 then loses as many, which
// takes them all off. It loses 2 more, which is more again: the passes
// dropped stay at the most, and the progress stays at the 3 folded.
TEST(ProductProgressTest, StopsAtTheMostThatACountHolds) {
  constexpr std::uint64_t kMost = std::numeric_limits<std::uint64_t>::max();
  base::diagnostic::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(kOneImageTile, &phase);
  progress.Folded(kNode2, Passes(3));
  EXPECT_EQ(phase.Work(), 3U);
  progress.Heard(kNode1, Passes(kMost));
  EXPECT_EQ(phase.Work(), kMost);
  progress.Dropped(kNode1, Passes(kMost));
  EXPECT_EQ(phase.Work(), 3U);
  progress.Dropped(kNode1, Passes(2));
  EXPECT_EQ(phase.Work(), 3U);
  static_cast<void>(phase.Finish());
}

}  // namespace
}  // namespace umbra::coordinator::run
