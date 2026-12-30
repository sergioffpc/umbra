// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a frame's learning phase on the coordinator node
// (src/coordinator/run/frame_learning.h), with render nodes that the test
// plays by hand (tests/coordinator/run/fake_render_node.h).
//
// The own render node sends light samples of a scene lit by one point light
// above a floor, so that the field that the coordinator node trains has light
// to learn. The checks:
//
// - The own render node traces four rounds, and every render node gets the
//   field before any pass. A render node that joins later gets it too.
// - Samples with no light render the frame unguided, and a later round
//   with no light keeps the field of the rounds before. A training that
//   fails for any other cause, in any round, fails the run.
// - A round that sends more light samples than its passes make is refused,
//   and loses the own render node.
// - Losing the own render node while it learns fails the run; a suspend or a
//   cancel does not.
// - An own render node with no device that has room for the frame fails the
//   run.
// - A round whose light samples stop coming for 15 s fails the run, though the
//   own render node still sends heartbeats.
// - A run without a render node of its own fails when a frame is guided, and
//   renders a stage that does not turn path guiding on.

#include "frame_learning.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "diagnostics_capture.h"
#include "fake_render_node.h"
#include "product_frame_state.h"
#include "stage_render.h"
#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/message.h"
#include "umbra/render/backend/guiding/field_arrays.h"
#include "umbra/render/backend/guiding/guiding_field.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::diagnostic::testing::ProgressCapture;
using ::umbra::base::diagnostic::testing::ProgressEvent;
using ::umbra::contract::pass::LightSample;
using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::network::protocol::FieldUse;
using ::umbra::network::protocol::FrameGuiding;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

// The samples of each round that the own render node sends: the most that a
// round's passes make. The stage's image of 2 × 2 pixels has a small image of
// 1 pixel. A round traces 4 passes of it, with one path per pass, and a path
// keeps at most 8 samples: 1 × 4 × 8 = 32. The coordinator node refuses a
// round that sends more.
constexpr std::size_t kSamples = 32;

// The samples of points of a floor, each lit by a point light 2 m above its
// middle with `light`. Each direction points at the light, drawn over the
// half of the directions above the floor.
//
// The points are a grid of 8 across by 4 deep, kSamples in all. The grid
// spans the floor from -1 m to 0.97 m across and deep, so a sample lies at
// each of its four corners.
std::vector<LightSample> FloorSamples(float light, float height = 0.0F) {
  std::vector<LightSample> samples;
  constexpr std::size_t kAcross = 8;
  constexpr std::size_t kDeep = 4;
  static_assert(kAcross * kDeep == kSamples);
  // From the first point of the grid to its last, across and deep.
  constexpr float kSpan = 1.97F;
  for (std::size_t index = 0; index < kSamples; ++index) {
    const float across =
        -1.0F + (kSpan * static_cast<float>(index % kAcross) / (kAcross - 1));
    const float deep =
        -1.0F + (kSpan * static_cast<float>(index / kAcross) / (kDeep - 1));
    const float length =
        std::sqrt((across * across) + (deep * deep) + (2.0F * 2.0F));
    samples.push_back({
        .position = base::math::Pointf<base::math::World>(across, height, deep),
        .direction = base::math::Vectorf<base::math::World>(
            -across / length, 2.0F / length, -deep / length),
        .light = light,
        .density = 1.0F / (2.0F * std::numbers::pi_v<float>),
        .distance = base::quantity::Meters<float>(length),
    });
  }
  return samples;
}

// Makes a run on CPU devices with a render node of its own, on which the
// frames of a stage that turns path guiding on learn (GuidedStageOf). The run
// stops through `control`, if any.
scripted::Configure Learning(
    checkpoint::RunControl* UMBRA_NULLABLE control = nullptr) {
  return [control](RunRequest& request) {
    request.own = OwnRenderNode::kForked;
    request.control = control;
    // A run on GPUs learns nothing.
    request.kind = contract::metric::DeviceKind::kCpu;
  };
}

// Reads the messages of `node` until kEnd. Returns whether it came.
bool EndsOn(FakeRenderNode& node) {
  for (scripted::Message message = node.Next();
       message.kind != MessageKind::kNone; message = node.Next()) {
    if (message.kind == MessageKind::kEnd) {
      return true;
    }
  }
  return false;
}

// Has `node` render every pass of frame 0, of `samples` passes, asking
// for each zone.
void RenderEveryPass(FakeRenderNode& node, std::uint32_t samples) {
  for (std::uint32_t folded = 0; folded < samples;) {
    const scripted::Passes taken = node.Ask(0);
    if (taken.first >= taken.second) {
      ADD_FAILURE() << "no taken";
      return;
    }
    node.SendFilm(0, taken.first, taken.second);
    folded += taken.second - taken.first;
  }
}

// Plays the own render node through every round of frame 0 with `samples`,
// and returns the field of the render that it gets. Each round but the last
// gets a field to learn with.
std::optional<network::protocol::FieldMessage> LearnEveryRound(
    FakeRenderNode& own, const std::vector<LightSample>& samples) {
  for (std::uint32_t round = 0; round < contract::pass::kLearningRounds.Value();
       ++round) {
    const auto learn = own.AwaitLearn();
    EXPECT_TRUE(learn.has_value());
    if (!learn.has_value()) {
      return std::nullopt;
    }
    EXPECT_EQ(learn->round, contract::pass::RoundIndex(round));
    EXPECT_EQ(learn->products, std::vector{base::quantity::ProductIndex(0)});
    // The run has no display, so the round sends no small image.
    EXPECT_EQ(learn->images, contract::pass::ImageUse::kNone);
    own.SendSamples(0, round, samples);
    if (round + 1 == contract::pass::kLearningRounds.Value()) {
      break;
    }
    const auto learning = own.AwaitField();
    EXPECT_TRUE(learning.has_value() && learning->use == FieldUse::kLearning &&
                !learning->bytes.empty());
  }
  return own.AwaitField();
}

// The events of the learning phase's progress among those `shown` saw.
std::vector<ProgressEvent> LearningEvents(const ProgressCapture& shown) {
  std::vector<ProgressEvent> events;
  for (const ProgressEvent& event : shown.Events()) {
    if (event.text == "Learning light for frame 1") {
      events.push_back(event);
    }
  }
  return events;
}

class FrameLearningTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// The own render node traces four rounds, and both render nodes get the field
// of the render before a pass: the other render node's request waits until
// then. The learning phase counts apart from the render phase, and shows in
// the progress as a phase of sixteen passes, before the product's line.
TEST_F(FrameLearningTest, EveryRenderNodeGetsTheFieldBeforeAnyPass) {
  const ProgressCapture shown;
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning());
  FakeRenderNode own(run, 1);
  own.BeOwn();
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  ASSERT_EQ(other.AwaitFrame(), 0U);
  EXPECT_EQ(own.guiding(), FrameGuiding::kGuided);
  EXPECT_EQ(other.guiding(), FrameGuiding::kGuided);
  other.AskOnly(0);
  EXPECT_TRUE(other.StaysQuiet());

  const auto field = LearnEveryRound(own, FloorSamples(1.0F));

  ASSERT_TRUE(field.has_value());
  EXPECT_EQ(field->use, FieldUse::kRendering);
  EXPECT_FALSE(field->bytes.empty());
  const auto others = other.AwaitField();
  ASSERT_TRUE(others.has_value());
  EXPECT_EQ(others->bytes, field->bytes);
  const contract::film::PassBatch taken = other.NextZone();
  ASSERT_FALSE(taken.IsEmpty());
  other.SendFilm(0, taken);
  RenderEveryPass(other, 2 - taken.size().Value());
  EXPECT_TRUE(EndsOn(own));
  EXPECT_TRUE(EndsOn(other));
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  const GuidingReport& guiding = figures->frames.front().guiding;
  EXPECT_EQ(guiding.outcome, GuidingOutcome::kGuided);
  EXPECT_EQ(guiding.samples.Value(), 4 * kSamples);
  EXPECT_EQ(guiding.render_node, base::identity::RenderNodeId{1});
  EXPECT_EQ(guiding.cameras.Value(), 1U);
  EXPECT_EQ(guiding.rounds.Value(), 4U);
  EXPECT_EQ(guiding.passes.Value(), 16U);
  // The small image of the 2 × 2 image: 1 pixel in 4 across and down,
  // rounded up.
  ASSERT_EQ(guiding.images.size(), 1U);
  EXPECT_EQ(guiding.images.front().width(), 1);
  EXPECT_EQ(guiding.images.front().height(), 1);
  EXPECT_GT(guiding.regions.Value(), 0U);
  EXPECT_EQ(guiding.field_bytes.Value(), field->bytes.size());
  EXPECT_EQ(guiding.sent_to.Value(), 2U);
  EXPECT_LE(guiding.trace + guiding.train + guiding.send, guiding.learning);
  EXPECT_GT(guiding.learning, contract::metric::PhaseTime::zero());
  EXPECT_LE(figures->frames.front().render + guiding.learning,
            figures->frames.front().time);
  const std::vector<ProgressEvent> events = LearningEvents(shown);
  ASSERT_EQ(events.size(), 2U);
  EXPECT_EQ(events.front().kind, ProgressEvent::Kind::kBegan);
  EXPECT_EQ(events.back().kind, ProgressEvent::Kind::kFinished);
  EXPECT_EQ(events.back().done, 16U);
  ASSERT_EQ(events.back().sizes.size(), 3U);
  EXPECT_EQ(events.back().sizes.front(), "128 samples");
  // The product's line begins after the learning phase's ends, so that its
  // time leaves the phase out.
  const std::vector<ProgressEvent> all = shown.Events();
  const auto learned = std::ranges::find_if(all, [](const ProgressEvent& e) {
    return e.kind == ProgressEvent::Kind::kFinished &&
           e.text.starts_with("Learning light");
  });
  const auto rendering = std::ranges::find_if(all, [](const ProgressEvent& e) {
    return e.kind == ProgressEvent::Kind::kBegan &&
           e.text.starts_with("Rendering");
  });
  EXPECT_LT(learned, rendering);
}

// A bounce starts its next ray a little off the surface, so the samples of a
// floor lie a little above it, and those of a wall a little inside the room.
// The surfaces that bound the samples, such as the walls of a room, are still
// guided: the field answers on the floor under the samples, and at its edge,
// a little beyond the last sample.
TEST_F(FrameLearningTest, TheFieldAnswersOnTheSurfacesAtTheEdgeOfItsSamples) {
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning());
  FakeRenderNode own(run, 1);
  own.BeOwn();
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  const auto field = LearnEveryRound(own, FloorSamples(1.0F, 1e-4F));
  ASSERT_TRUE(field.has_value());
  const auto arrays = render::backend::guiding::FieldArrays::Read(
      field->bytes, base::bridge::openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  const render::backend::guiding::GuidingField view = arrays->View();

  // The samples lie from -1 to 0.97 across and deep, 0.1 mm above the floor.
  for (const auto& point : {
           base::math::Pointf<base::math::World>(0.0F, 0.0F, 0.0F),
           base::math::Pointf<base::math::World>(-1.0F, 0.0F, -1.0F),
           base::math::Pointf<base::math::World>(0.98F, 0.0F, 0.98F),
       }) {
    EXPECT_TRUE(
        view.Choose(point, base::quantity::UniformNumber(0.5F)).has_value())
        << point.x() << ", " << point.y() << ", " << point.z();
  }
  RenderEveryPass(own, 2);
  EXPECT_TRUE(EndsOn(own));
  EXPECT_TRUE(run.Result().has_value());
}

// A render node that joins once the field has gone out gets it after the
// frame's announcement.
TEST_F(FrameLearningTest, ARenderNodeThatJoinsLaterGetsTheField) {
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning());
  FakeRenderNode own(run, 1);
  own.BeOwn();
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  const auto field = LearnEveryRound(own, FloorSamples(1.0F));
  ASSERT_TRUE(field.has_value());

  FakeRenderNode late(run, 1, 0, "render-02");
  ASSERT_TRUE(late.Join().has_value());
  ASSERT_EQ(late.AwaitFrame(), 0U);
  const auto lates = late.AwaitField();

  ASSERT_TRUE(lates.has_value());
  EXPECT_EQ(lates->bytes, field->bytes);
  RenderEveryPass(own, 2);
  EXPECT_TRUE(EndsOn(own));
  EXPECT_TRUE(EndsOn(late));
  EXPECT_TRUE(run.Result().has_value());
}

// Samples that carry no light leave nothing to guide toward: after round 0,
// every render node gets an empty field, and the frame renders unguided.
TEST_F(FrameLearningTest, SamplesWithNoLightRenderTheFrameUnguided) {
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning());
  FakeRenderNode own(run, 1);
  own.BeOwn();
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  ASSERT_TRUE(own.AwaitLearn().has_value());

  own.SendSamples(0, 0, FloorSamples(0.0F));
  const auto field = own.AwaitField();

  ASSERT_TRUE(field.has_value());
  EXPECT_EQ(field->use, FieldUse::kRendering);
  EXPECT_TRUE(field->bytes.empty());
  RenderEveryPass(own, 2);
  EXPECT_TRUE(EndsOn(own));
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  EXPECT_EQ(figures->frames.front().guiding.outcome, GuidingOutcome::kNoLight);
}

// FloorSamples(1.0F), but for one sample whose light over its density is
// larger than any float: a light sample by its rules, which Open PGL cannot
// train on.
std::vector<LightSample> UntrainableSamples() {
  std::vector<LightSample> samples = FloorSamples(1.0F);
  samples.front().light = 3e38F;
  samples.front().density = 1e-3F;
  return samples;
}

// Whether `figures`, the result of a run, is the failure of frame 0's
// learning phase.
bool IsLearningFailure(
    const std::expected<RunFigures, base::core::Error>& figures) {
  return !figures.has_value() &&
         figures.error().message().find(
             "the learning phase of frame 0 failed") != std::string::npos;
}

// Samples that carry light, but that Open PGL refuses, fail the run: only
// samples with no light at all render the frame unguided.
TEST_F(FrameLearningTest, ATrainingThatFailsOnSamplesWithLightFailsTheRun) {
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning());
  FakeRenderNode own(run, 1);
  own.BeOwn();
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  ASSERT_TRUE(own.AwaitLearn().has_value());

  own.SendSamples(0, 0, UntrainableSamples());

  const auto figures = run.Result();
  EXPECT_TRUE(IsLearningFailure(figures))
      << (figures.has_value() ? "the run succeeded"
                              : figures.error().message());
}

// A round after the first whose training fails fails the run too: the frame
// does not render with the field of the rounds before, nor unguided.
TEST_F(FrameLearningTest, ALaterRoundThatFailsToTrainFailsTheRun) {
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning());
  FakeRenderNode own(run, 1);
  own.BeOwn();
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  ASSERT_TRUE(own.AwaitLearn().has_value());
  own.SendSamples(0, 0, FloorSamples(1.0F));
  const auto learning = own.AwaitField();
  ASSERT_TRUE(learning.has_value() && learning->use == FieldUse::kLearning);
  ASSERT_TRUE(own.AwaitLearn().has_value());

  own.SendSamples(0, 1, UntrainableSamples());

  const auto figures = run.Result();
  EXPECT_TRUE(IsLearningFailure(figures))
      << (figures.has_value() ? "the run succeeded"
                              : figures.error().message());
}

// A round after the first whose samples carry no light has nothing to add:
// the field of the rounds before goes on, and the frame renders guided.
TEST_F(FrameLearningTest,
       ALaterRoundWithNoLightKeepsTheFieldOfTheRoundsBefore) {
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning());
  FakeRenderNode own(run, 1);
  own.BeOwn();
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  ASSERT_TRUE(own.AwaitLearn().has_value());
  own.SendSamples(0, 0, FloorSamples(1.0F));
  const auto learning = own.AwaitField();
  ASSERT_TRUE(learning.has_value() && learning->use == FieldUse::kLearning);
  for (std::uint32_t round = 1; round < contract::pass::kLearningRounds.Value();
       ++round) {
    ASSERT_TRUE(own.AwaitLearn().has_value());
    own.SendSamples(0, round, FloorSamples(0.0F));
    if (round + 1 < contract::pass::kLearningRounds.Value()) {
      ASSERT_TRUE(own.AwaitField().has_value());
    }
  }

  const auto field = own.AwaitField();

  ASSERT_TRUE(field.has_value());
  EXPECT_EQ(field->use, FieldUse::kRendering);
  EXPECT_EQ(field->bytes, learning->bytes);
  RenderEveryPass(own, 2);
  EXPECT_TRUE(EndsOn(own));
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->frames.front().guiding.outcome, GuidingOutcome::kGuided);
}

// The own render node lost while it learns fails the run, naming the frame:
// no render node could render the frame with its field.
TEST_F(FrameLearningTest, LosingTheOwnRenderNodeWhileItLearnsFailsTheRun) {
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning());
  FakeRenderNode own(run, 1);
  own.BeOwn();
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  ASSERT_EQ(other.AwaitFrame(), 0U);
  ASSERT_TRUE(own.AwaitLearn().has_value());

  own.Vanish();

  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_NE(
      figures.error().message().find("the learning phase of frame 0 failed"),
      std::string::npos)
      << figures.error().message();
}

// An own render node none of whose devices has room for the frame fails the
// run, naming the frame and the render node: no device traces the learning
// phase, though another render node has room to render.
TEST_F(FrameLearningTest, AnOwnRenderNodeWithNoRoomForTheFrameFailsTheRun) {
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning());
  // The own render node has one device, which sits the frame out.
  FakeRenderNode own(run, 1, 1);
  own.BeOwn();
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_TRUE(other.Join().has_value());
  // The own render node's commit alone fails the run, which may end before
  // the other render node reads the frame. So the other one reads nothing.
  ASSERT_EQ(own.AwaitFrame(), 0U);

  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kResourceExhausted);
  EXPECT_EQ(figures.error().message(),
            "the learning phase of frame 0 failed: no device of render node 1 "
            "(render-01), which learns the field, has room for the frame");
}

// A round whose light samples stop coming fails the run. The own render node
// goes on sending heartbeats, and nothing else: its device hangs, and its
// heartbeats come from a thread of their own.
//
//   clock, s    0           10                   25
//   own         ├─ kLearn ──┼─ a chunk ──────────┼─ the phase fails
//
// A chunk of the round's samples comes after 10 s. After 20 s, 10 s after the
// chunk, the coordinator node still waits. After 28 s, the run has failed,
// naming the frame and the round. The coordinator node may read the
// chunk a second of the clock after the render node sent it, so the test
// goes well past the 25 s.
TEST_F(FrameLearningTest, ARoundWithNoLightSampleFor15SecondsFailsTheRun) {
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning());
  FakeRenderNode own(run, 1);
  own.BeOwn();
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  ASSERT_TRUE(own.AwaitLearn().has_value());

  scripted::BeatFor(run, std::chrono::seconds(10), {&own});
  own.SendSomeSamples(0, 0, FloorSamples(1.0F));
  scripted::BeatFor(run, std::chrono::seconds(10), {&own});
  EXPECT_TRUE(own.StaysQuiet());
  scripted::BeatFor(run, std::chrono::seconds(8), {&own},
                    scripted::Heartbeats::kMayFail);

  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_NE(
      figures.error().message().find("the learning phase of frame 0 failed"),
      std::string::npos)
      << figures.error().message();
  EXPECT_NE(figures.error().message().find(
                "sent no light sample of round 0 for 15 s"),
            std::string::npos)
      << figures.error().message();
}

// A suspend while the own render node learns stops the phase, and is no
// failure: the render nodes are asked to stop, and the run suspends.
TEST_F(FrameLearningTest, ASuspendWhileLearningIsNoFailure) {
  const ProgressCapture shown;
  checkpoint::RunControl control;
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning(&control));
  FakeRenderNode own(run, 1);
  own.BeOwn();
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  ASSERT_TRUE(own.AwaitLearn().has_value());

  control.Request(checkpoint::RunStop::kSuspend);
  EXPECT_EQ(own.Next().kind, MessageKind::kStop);
  own.Leave("asked to stop");

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kSuspend);
  const std::vector<ProgressEvent> events = LearningEvents(shown);
  ASSERT_FALSE(events.empty());
  EXPECT_EQ(events.back().kind, ProgressEvent::Kind::kStopped);
  EXPECT_EQ(events.back().stop, base::diagnostic::PhaseStop::kSuspended);
}

// A cancel while the own render node learns ends the run at once, and is no
// failure.
TEST_F(FrameLearningTest, ACancelWhileLearningIsNoFailure) {
  checkpoint::RunControl control;
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning(&control));
  FakeRenderNode own(run, 1);
  own.BeOwn();
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  ASSERT_TRUE(own.AwaitLearn().has_value());
  own.SendSamples(0, 0, FloorSamples(1.0F));

  control.Request(checkpoint::RunStop::kCancel);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kCancel);
}

// --to-pass counts the passes of the image alone: the eight passes of the
// learning phase's small image do not count, and a run that stops at pass 2 of
// 4 renders two passes of the image after them.
TEST_F(FrameLearningTest, ToPassCountsThePassesOfTheImageAlone) {
  CoordinatorNodeRun run(scripted::GuidedStageOf(4), 1, Cluster::kYes,
                         [](RunRequest& request) {
                           request.own = OwnRenderNode::kForked;
                           request.to_pass = base::quantity::PassCount(2);
                           request.kind = contract::metric::DeviceKind::kCpu;
                         });
  FakeRenderNode own(run, 1);
  own.BeOwn();
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  ASSERT_TRUE(LearnEveryRound(own, FloorSamples(1.0F)).has_value());

  RenderEveryPass(own, 2);
  EXPECT_TRUE(own.NextZone().IsEmpty());
  EXPECT_TRUE(EndsOn(own));
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->unfinished.Value(), 1U);
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().passes_folded.Value(), 2U);
}

// A run without a render node of its own, as with --devices=none,cpu or
// --devices=none,gpu, fails when its stage turns path guiding on: no render
// node learns the field. It fails before any render node renders, and the
// error names the settings and the two ways out.
TEST_F(FrameLearningTest, AGuidedRunWithNoRenderNodeOfItsOwnFails) {
  for (const auto kind : {contract::metric::DeviceKind::kCpu,
                          contract::metric::DeviceKind::kGpu}) {
    CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                           [kind](RunRequest& request) {
                             request.own = OwnRenderNode::kNone;
                             request.kind = kind;
                           });
    const auto figures = run.Result();
    ASSERT_FALSE(figures.has_value());
    EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kInvalidArgument);
    const std::string_view name =
        kind == contract::metric::DeviceKind::kCpu ? "cpu" : "gpu";
    EXPECT_EQ(figures.error().message(),
              std::format("/Render/final: path guiding learns on the "
                          "coordinator node's own render node, and "
                          "--devices=none,{} forks none: give the "
                          "coordinator node devices, as with "
                          "--devices=all,{}, or set umbra:pathGuiding to "
                          "false",
                          name, name));
  }
}

// A run without a render node of its own renders a stage that does not turn
// path guiding on: its frames are announced unguided, and their report says
// that the stage did not ask for guiding.
TEST_F(FrameLearningTest, AnUnguidedRunWithNoRenderNodeOfItsOwnRenders) {
  CoordinatorNodeRun run(2, 1, Cluster::kYes, [](RunRequest& request) {
    request.own = OwnRenderNode::kNone;
    request.kind = contract::metric::DeviceKind::kCpu;
  });
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.guiding(), FrameGuiding::kUnguided);
  RenderEveryPass(node, 2);
  EXPECT_TRUE(EndsOn(node));
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->frames.front().guiding.outcome,
            GuidingOutcome::kOffInScene);
}

// A run with a render node of its own can learn any frame, on CPUs or on
// GPUs. A run without one can render only frames that do not ask for
// guiding: one guided frame among them fails the check.
TEST(FrameGuidingTest, OnlyARunWithItsOwnRenderNodeLearnsAGuidedFrame) {
  using contract::product::PathGuiding;
  const std::array unguided = {PathGuiding::kOff, PathGuiding::kOff};
  const std::array some = {PathGuiding::kOff, PathGuiding::kOn};
  for (const auto kind : {contract::metric::DeviceKind::kCpu,
                          contract::metric::DeviceKind::kGpu}) {
    RunRequest request;
    request.own = OwnRenderNode::kForked;
    request.kind = kind;
    RunRequest none = request;
    none.own = OwnRenderNode::kNone;

    EXPECT_TRUE(
        CheckGuidedFramesLearn(request, "/Render/final", some).has_value());
    EXPECT_TRUE(
        CheckGuidedFramesLearn(none, "/Render/final", unguided).has_value());
    const auto refused = CheckGuidedFramesLearn(none, "/Render/final", some);
    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error().code(), base::core::ErrorCode::kInvalidArgument);
  }
}

// A product with one var of `source`.
contract::product::RenderProduct ProductWith(
    contract::product::RenderVarSource source) {
  contract::product::RenderProduct product;
  contract::product::RenderVar var;
  var.name = "var";
  var.source = source;
  product.vars.push_back(var);
  return product;
}

// The products of `frames` frames, each with one product of one var of
// `source`.
std::vector<std::vector<contract::product::RenderProduct>> FramesWith(
    contract::product::RenderVarSource source, std::size_t frames) {
  return {frames, {ProductWith(source)}};
}

// A run whose frames have a guiding var, and some of which render unguided,
// warns once that their guiding var is black. A run whose unguided frames
// have no guiding var, or whose frames with one are guided, does not warn.
TEST(FrameGuidingTest, AGuidingVarOfAnUnguidedFrameWarnsOnce) {
  using contract::product::PathGuiding;
  using contract::product::RenderVarSource;
  const std::vector<std::vector<contract::product::RenderProduct>> shown = {
      {ProductWith(RenderVarSource::kGuiding)},
      {ProductWith(RenderVarSource::kColor),
       ProductWith(RenderVarSource::kGuiding)},
      {ProductWith(RenderVarSource::kGuiding)},
  };
  const std::array some = {PathGuiding::kOn, PathGuiding::kOff,
                           PathGuiding::kOff};
  const std::array all = {PathGuiding::kOn, PathGuiding::kOn, PathGuiding::kOn};
  {
    const base::diagnostic::testing::LogCapture capture;
    WarnOfBlackGuidingVar(shown, some);
    EXPECT_EQ(capture.CountAt(base::diagnostic::LogLevel::kWarning), 1U);
    EXPECT_NE(capture.Text().find("guiding var is black"), std::string::npos)
        << capture.Text();
  }
  {
    const base::diagnostic::testing::LogCapture capture;
    WarnOfBlackGuidingVar(FramesWith(RenderVarSource::kColor, 3), some);
    WarnOfBlackGuidingVar(shown, all);
    EXPECT_EQ(capture.CountAt(base::diagnostic::LogLevel::kWarning), 0U);
  }
}

// A product frame of camera prim `camera`, whose data window is `width` by
// `height` pixels.
std::unique_ptr<ProductFrameState> ProductOf(std::string camera,
                                             std::int32_t width,
                                             std::int32_t height) {
  auto state = std::make_unique<ProductFrameState>();
  state->product.camera_prim = std::move(camera);
  state->product.window = {.first = {0, 0}, .end = {width, height}};
  state->product.scene_window = state->product.window;
  return state;
}

// A learning phase traces each camera prim once, through its product with the
// largest data window, the first on a tie. Two products that look through
// different cameras are both traced.
TEST(FrameCamerasTest, EachCameraPrimIsTracedOnceAtItsLargest) {
  std::vector<std::unique_ptr<ProductFrameState>> products;
  products.push_back(ProductOf("/World/near", 100, 100));
  products.push_back(ProductOf("/World/far", 50, 50));
  products.push_back(ProductOf("/World/near", 200, 100));
  products.push_back(ProductOf("/World/far", 50, 50));

  EXPECT_EQ(CamerasOf(products),
            (std::vector{base::quantity::ProductIndex(1),
                         base::quantity::ProductIndex(2)}));
}

// A round's passes make only so many light samples, and the coordinator node
// keeps no more of a round. For the stage here that is kSamples, 32 samples.
//
// The own render node sends 32 samples in a chunk that says more follow. The
// coordinator node takes them. The own render node sends 1 more. No round
// makes it, so the coordinator node refuses the chunk and loses the render
// node, without waiting for the round's last chunk. The own render node is
// the one that learns, so the learning phase fails, and the run with it.
TEST_F(FrameLearningTest, ARoundOfMoreSamplesThanItsPassesMakeIsRefused) {
  CoordinatorNodeRun run(scripted::GuidedStageOf(2), 1, Cluster::kYes,
                         Learning());
  FakeRenderNode own(run, 1);
  own.BeOwn();
  ASSERT_TRUE(own.Join().has_value());
  ASSERT_EQ(own.AwaitFrame(), 0U);
  ASSERT_TRUE(own.AwaitLearn().has_value());
  const std::vector<LightSample> samples = FloorSamples(1.0F);
  ASSERT_EQ(samples.size(), kSamples);
  static_assert(kSamples == 32, "the fault below names 32, and one more");

  own.SendSomeSamples(0, 0, samples);
  EXPECT_TRUE(own.StaysQuiet());
  EXPECT_TRUE(own.TryBeat(0));
  own.SendSomeSamples(0, 0, std::span(samples).first(1));

  // The coordinator node closes the connection of a render node that it
  // loses.
  EXPECT_EQ(own.Next().kind, MessageKind::kNone);
  // A coordinator node that wrongly took the sample would now wait for the
  // round's last chunk. Closing the connection makes the test fail then,
  // rather than hang.
  own.Vanish();
  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_TRUE(IsLearningFailure(figures)) << figures.error().message();
  EXPECT_NE(figures.error().message().find(
                "33 light samples of round 0, more than the 32 that its "
                "passes make"),
            std::string::npos)
      << figures.error().message();
}

}  // namespace
}  // namespace umbra::coordinator::run
