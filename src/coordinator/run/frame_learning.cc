// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How FrameLearning (src/coordinator/run/frame_learning.h) moves a frame's
// learning phase on, trains its field and sends it out.

#include "frame_learning.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "frame_passes.h"
#include "members.h"
#include "product_frame_state.h"
#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/protocol.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
namespace openpgl = ::umbra::base::bridge::openpgl;

// The pixels of `product`'s data window.
std::int64_t PixelsOf(const contract::product::RenderProduct& product) {
  return static_cast<std::int64_t>(product.window.width()) *
         product.window.height();
}

// `sample`, as the bridge takes it. Its direction has unit length within
// kUnitTolerance (contract::pass::IsLightSample), so it is normalized again.
openpgl::Sample BridgeSampleOf(const contract::pass::LightSample& sample) {
  return {
      .position = sample.position,
      .direction = base::math::Normalized(sample.direction).direction,
      .light = sample.light,
      .density = sample.density,
      .distance = sample.distance,
  };
}

// Trains `field` on `samples`, making it first, inside the box of the
// samples, when it holds none. Returns the field's bytes. Fails as the
// bridge's Field::Create, Train or Export fail.
std::expected<std::vector<std::byte>, Error> TrainField(
    std::optional<openpgl::Field>& field,
    std::span<const openpgl::Sample> samples) {
  if (!field.has_value()) {
    base::math::Boxf<base::math::World> bounds;
    for (const openpgl::Sample& sample : samples) {
      bounds.ExtendBy(sample.position);
    }
    auto made = openpgl::Field::Create(bounds);
    if (!made.has_value()) {
      return std::unexpected(std::move(made.error()));
    }
    field.emplace(*std::move(made));
  }
  if (auto trained = field->Train(samples); !trained.has_value()) {
    return std::unexpected(std::move(trained.error()));
  }
  return field->Export();
}

}  // namespace

network::protocol::FrameGuiding GuidingOf(
    const RunRequest& request, contract::product::PathGuiding guiding) {
  return guiding == contract::product::PathGuiding::kOn &&
                 request.kind == contract::metric::DeviceKind::kCpu &&
                 request.own == OwnRenderNode::kForked
             ? network::protocol::FrameGuiding::kGuided
             : network::protocol::FrameGuiding::kUnguided;
}

void WarnIfNoneLearns(const RunRequest& request,
                      std::span<const contract::product::PathGuiding> guiding) {
  if (request.kind != contract::metric::DeviceKind::kCpu ||
      request.own != OwnRenderNode::kNone ||
      std::ranges::find(guiding, contract::product::PathGuiding::kOn) ==
          guiding.end()) {
    return;
  }
  UMBRA_LOG_WARNING(kCluster,
                    "The frames render unguided: path guiding learns on the "
                    "coordinator node's own render node, and "
                    "--devices=none,cpu starts none");
}

std::vector<base::quantity::ProductIndex> CamerasOf(
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames) {
  // The product chosen for each camera prim so far.
  std::map<std::string_view, base::quantity::ProductIndex> chosen;
  for (base::quantity::ProductIndex index;
       index.Position() < product_frames.size(); ++index) {
    const contract::product::RenderProduct& product =
        product_frames.at(index.Position())->product;
    const auto [kept, added] = chosen.try_emplace(product.camera_prim, index);
    if (!added &&
        PixelsOf(product) >
            PixelsOf(product_frames.at(kept->second.Position())->product)) {
      kept->second = index;
    }
  }
  std::vector<base::quantity::ProductIndex> cameras;
  cameras.reserve(chosen.size());
  for (const auto& [camera, index] : chosen) {
    cameras.push_back(index);
  }
  std::ranges::sort(cameras);
  return cameras;
}

FrameLearning::FrameLearning(base::quantity::FrameIndex frame,
                             std::optional<base::quantity::TimeCode> time_code,
                             network::protocol::FrameGuiding guiding,
                             std::vector<base::quantity::ProductIndex> cameras,
                             const RenderNodeAwaited& awaited)
    : frame_(frame),
      name_(time_code.has_value()
                ? std::format("Learning light for frame {}", *time_code)
                : std::string("Learning light")),
      cameras_(std::move(cameras)),
      awaited_(&awaited) {
  if (guiding == network::protocol::FrameGuiding::kGuided &&
      !cameras_.empty()) {
    stage_ = Stage::kAwaiting;
  }
}

FrameLearning::~FrameLearning() = default;

bool FrameLearning::IsHolding() const {
  return stage_ != Stage::kOff && stage_ != Stage::kDone;
}

void FrameLearning::Committed(Member& member, Members& members) {
  if (stage_ != Stage::kAwaiting ||
      member.origin != network::protocol::NodeOrigin::kForked) {
    return;
  }
  own_ = member.figures.number;
  started_ = std::chrono::steady_clock::now();
  progress_ = std::make_unique<base::diagnostic::ProgressPhase>(
      name_, "rounds", contract::pass::kLearningRounds.Value());
  if (member.fit.value_or(0) == 0) {
    Fail(Error(ErrorCode::kResourceExhausted,
               std::format("no device of {}, which learns the field, has room "
                           "for the frame",
                           member.Name())));
    return;
  }
  UMBRA_LOG_DEBUG(kCluster, "learn: frame {}, {} cameras, on {}", frame_,
                  cameras_.size(), member.Name());
  Learn(contract::pass::RoundIndex(0), members);
}

std::expected<void, Fault> FrameLearning::Samples(
    const Member& member, std::span<const std::byte> payload) {
  auto chunk = network::protocol::ReadSamples(payload);
  if (!chunk.has_value()) {
    return std::unexpected(Fault(chunk.error().message()));
  }
  if (stage_ != Stage::kTracing || member.figures.number != own_ ||
      chunk->frame != frame_ || chunk->round != round_) {
    UMBRA_LOG_DEBUG(kCluster, "samples of frame {}, round {} of {} dropped",
                    chunk->frame, chunk->round, member.Name());
    return {};
  }
  for (const contract::pass::LightSample& sample : chunk->samples) {
    samples_.push_back(BridgeSampleOf(sample));
  }
  if (chunk->part == network::protocol::ChunkPart::kLast) {
    StartTraining();
  }
  return {};
}

std::expected<Released, Error> FrameLearning::Advance(Members& members) {
  if (stage_ == Stage::kAwaiting) {
    CheckOwnComing(members);
  }
  if (failed_.has_value()) {
    return std::unexpected(*failed_);
  }
  if (stage_ != Stage::kTraining) {
    return Released::kNo;
  }
  std::optional<std::expected<std::vector<std::byte>, Error>> result;
  {
    const std::scoped_lock lock(mutex_);
    result = std::exchange(result_, std::nullopt);
  }
  if (!result.has_value()) {
    return Released::kNo;
  }
  training_.join();
  progress_->Add(1);
  const Released released = Trained(*std::move(result), members);
  if (failed_.has_value()) {
    return std::unexpected(*failed_);
  }
  return released;
}

void FrameLearning::Announce(Member& member, Members& members) const {
  if (stage_ != Stage::kDone || outcome_ == GuidingOutcome::kStopped) {
    return;
  }
  for (const network::protocol::FieldChunk& chunk :
       network::protocol::ChunksOf({
           .frame = frame_,
           .use = network::protocol::FieldUse::kRendering,
           .bytes = rendering_,
       })) {
    members.Send(member, chunk);
  }
}

void FrameLearning::Gone(const Member& member, std::string_view why) {
  if (!IsHolding() || member.origin != network::protocol::NodeOrigin::kForked) {
    return;
  }
  Fail(Error(ErrorCode::kUnavailable,
             std::format("{}, which learns the field, is gone: {}",
                         member.Name(), why)));
}

void FrameLearning::Stop(base::diagnostic::PhaseStop why) {
  if (!IsHolding()) {
    return;
  }
  if (progress_ != nullptr) {
    progress_->Stop(why);
  }
  End(GuidingOutcome::kStopped);
}

GuidingReport FrameLearning::report() const {
  return {
      .outcome = outcome_,
      .learning = started_.has_value() && ended_.has_value()
                      ? contract::metric::PhaseTime(*ended_ - *started_)
                      : contract::metric::PhaseTime::zero(),
      .samples = trained_samples_,
  };
}

void FrameLearning::Fail(const Error& error) {
  if (failed_.has_value()) {
    return;
  }
  failed_ = Error(error.code(),
                  std::format("the learning phase of frame {} failed: {}",
                              frame_, error.message()));
  if (progress_ != nullptr) {
    progress_->Fail();
  }
  End(GuidingOutcome::kOff);
}

void FrameLearning::CheckOwnComing(const Members& members) {
  const Member* const UMBRA_NULLABLE own = members.Own();
  if (own != nullptr && !own->IsLive()) {
    Fail(Error(ErrorCode::kUnavailable,
               std::format("{}, which learns the field, left the run before "
                           "the frame",
                           own->Name())));
    return;
  }
  if (own == nullptr && *awaited_ != nullptr &&
      (*awaited_)() == Awaited::kGone) {
    Fail(Error(ErrorCode::kUnavailable,
               "the coordinator node's own render node, which learns the "
               "field, ended before it joined"));
  }
}

void FrameLearning::Learn(contract::pass::RoundIndex round, Members& members) {
  Member* const UMBRA_NULLABLE own = members.Find(own_);
  if (own == nullptr || !own->IsLive()) {
    Fail(Error(ErrorCode::kUnavailable,
               "the render node that learns the field is gone"));
    return;
  }
  round_ = round;
  stage_ = Stage::kTracing;
  members.Send(*own, network::protocol::LearnRound{
                         .frame = frame_,
                         .round = round,
                         .products = cameras_,
                     });
}

void FrameLearning::StartTraining() {
  stage_ = Stage::kTraining;
  trained_samples_ += contract::pass::LightSampleCount(
      static_cast<std::uint32_t>(samples_.size()));
  UMBRA_LOG_DEBUG(kCluster, "train: frame {}, round {}, {} samples", frame_,
                  round_, samples_.size());
  training_ = std::jthread([this, samples = std::exchange(samples_, {})] {
    auto trained = TrainField(field_, samples);
    const std::scoped_lock lock(mutex_);
    result_ = std::move(trained);
  });
}

Released FrameLearning::Trained(
    std::expected<std::vector<std::byte>, Error> trained, Members& members) {
  if (!trained.has_value()) {
    // The samples were checked as they came, so the bridge refuses them only
    // when there are none, or none carries light: nothing to guide toward.
    if (trained.error().code() != ErrorCode::kInvalidArgument) {
      Fail(Error(trained.error().code(),
                 std::format("the field did not train: {}",
                             trained.error().message())));
      return Released::kNo;
    }
    UMBRA_LOG_WARNING(kCluster,
                      "Frame {} renders unguided: its learning phase found no "
                      "light ({})",
                      frame_, trained.error().message());
    outcome_ = GuidingOutcome::kNoLight;
    Release(members, {});
    return Released::kYes;
  }
  if (round_.Value() + 1 < contract::pass::kLearningRounds.Value()) {
    SendForRound(members, *std::move(trained));
    Learn(contract::pass::RoundIndex(round_.Value() + 1), members);
    return Released::kNo;
  }
  outcome_ = GuidingOutcome::kGuided;
  Release(members, *std::move(trained));
  return Released::kYes;
}

void FrameLearning::SendForRound(Members& members,
                                 std::vector<std::byte> field) const {
  Member* const UMBRA_NULLABLE own = members.Find(own_);
  if (own == nullptr || !own->IsLive()) {
    return;
  }
  for (const network::protocol::FieldChunk& chunk :
       network::protocol::ChunksOf({
           .frame = frame_,
           .use = network::protocol::FieldUse::kLearning,
           .bytes = std::move(field),
       })) {
    members.Send(*own, chunk);
  }
}

void FrameLearning::Release(Members& members, std::vector<std::byte> field) {
  rendering_ = std::move(field);
  const GuidingOutcome outcome = outcome_;
  End(outcome);
  static_cast<void>(progress_->Finish(
      {{.value = trained_samples_.Value(), .noun = "light samples"}}));
  UMBRA_LOG_DEBUG(kCluster, "field: frame {}, {} bytes, to every render node",
                  frame_, rendering_.size());
  for (Member* const member : members.accepted()) {
    if (member->IsLive()) {
      Announce(*member, members);
    }
  }
}

void FrameLearning::End(GuidingOutcome outcome) {
  stage_ = Stage::kDone;
  outcome_ = outcome;
  ended_ = std::chrono::steady_clock::now();
}

}  // namespace umbra::coordinator::run
