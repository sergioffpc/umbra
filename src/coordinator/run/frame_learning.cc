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
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "frame_passes.h"
#include "hang_watch.h"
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
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/quantity/time_code.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/chunks.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/protocol.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
namespace openpgl = ::umbra::base::bridge::openpgl;

// The pixels of `product`'s data window that the scene gives, which the
// learning phase traces whatever the crop.
std::int64_t PixelsOf(const contract::product::RenderProduct& product) {
  return static_cast<std::int64_t>(product.scene_window.width()) *
         product.scene_window.height();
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

// How far the box of a field reaches past the box of its first samples, on
// every side, as a share of the diagonal of that box.
//
// A field answers inside its box alone. A bounce starts its next ray a little
// off the surface, on the side the ray leaves, so a sample lies a little
// inside the room, and the box of the samples a little inside the surfaces
// that bound them:
//
//   ceiling ──────────────────────  surface: a bounce asks the field here
//           · · · · · · · · · · ·   samples
//
// Without the margin, a room whose walls bound its samples asks its field on
// the walls, the floor and the ceiling, outside the box, and gets no answer:
// it renders unguided, and pays for guiding all the same. 1% reaches past the
// rounding of those offsets at any scale, and past the edges of surfaces that
// the first round's paths barely missed. The field learns where its samples
// are, so the space past them costs nothing.
constexpr float kBoundsMargin = 0.01F;

// The box of `samples`, enlarged by kBoundsMargin on every side.
base::math::Boxf<base::math::World> BoundsOf(
    std::span<const openpgl::Sample> samples) {
  base::math::Boxf<base::math::World> bounds;
  for (const openpgl::Sample& sample : samples) {
    bounds.ExtendBy(sample.position);
  }
  const float margin =
      kBoundsMargin * base::math::Length(bounds.Max() - bounds.Min());
  const base::math::Vectorf<base::math::World> reach(margin, margin, margin);
  return {bounds.Min() - reach, bounds.Max() + reach};
}

// Whether some sample of `samples` carries light.
bool HasLight(std::span<const openpgl::Sample> samples) {
  return std::ranges::any_of(
      samples, [](const openpgl::Sample& sample) { return sample.light > 0; });
}

// Trains `field` on `samples`, making it first, inside the box of the
// samples (BoundsOf), when it holds none. Returns the field's bytes.
//
// Samples that carry no light, or none at all, teach nothing. Before any
// field, the bytes are empty then: the frame renders unguided. After a round
// that trained one, the field stays as it was, and its bytes are those of the
// rounds before. Every other refusal of the bridge's Field::Create, Train or
// Export is a failure.
std::expected<std::vector<std::byte>, Error> TrainField(
    std::optional<openpgl::Field>& field,
    std::span<const openpgl::Sample> samples) {
  if (!HasLight(samples)) {
    return field.has_value() ? field->Export() : std::vector<std::byte>();
  }
  if (!field.has_value()) {
    auto made = openpgl::Field::Create(BoundsOf(samples));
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

// Whether `products` has a guiding var.
bool HasGuidingVar(std::span<const contract::product::RenderProduct> products) {
  return std::ranges::any_of(
      products, [](const contract::product::RenderProduct& product) {
        return std::ranges::any_of(
            product.vars, [](const contract::product::RenderVar& var) {
              return var.source == contract::product::RenderVarSource::kGuiding;
            });
      });
}

}  // namespace

std::expected<void, Error> CheckGuidedFramesLearn(
    const RunRequest& request, std::string_view settings,
    std::span<const contract::product::PathGuiding> guiding) {
  if (request.own == OwnRenderNode::kForked ||
      !std::ranges::contains(guiding, contract::product::PathGuiding::kOn)) {
    return {};
  }
  const std::string_view kind = contract::metric::DeviceKindName(request.kind);
  return std::unexpected(Error(
      ErrorCode::kInvalidArgument,
      std::format("{}: path guiding learns on the coordinator node's own "
                  "render node, and --devices=none,{} forks none: give the "
                  "coordinator node devices, as with --devices=all,{}, or set "
                  "{} to false",
                  settings, kind, kind, contract::product::kPathGuidingName)));
}

GuidingOutcome GuidingOf(contract::product::PathGuiding guiding) {
  return guiding == contract::product::PathGuiding::kOn
             ? GuidingOutcome::kGuided
             : GuidingOutcome::kOffInScene;
}

void WarnOfBlackGuidingVar(
    std::span<const std::vector<contract::product::RenderProduct>> products,
    std::span<const contract::product::PathGuiding> guiding) {
  for (const auto& [frame_products, frame_guiding] :
       std::views::zip(products, guiding)) {
    if (frame_guiding == contract::product::PathGuiding::kOff &&
        HasGuidingVar(frame_products)) {
      UMBRA_LOG_WARNING(kCluster,
                        "The guiding var is black in the frames that render "
                        "unguided, which have no guiding field to show");
      return;
    }
  }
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
                             GuidingOutcome guiding, LearningCameras cameras,
                             const RenderNodeAwaited& awaited)
    : frame_(frame),
      name_(time_code.has_value()
                ? std::format("Learning light for frame {}", *time_code)
                : std::string("Learning light")),
      cameras_(std::move(cameras.products)),
      images_(cameras.images),
      windows_(std::move(cameras.windows)),
      awaited_(&awaited) {
  report_.outcome = guiding;
  if (guiding == GuidingOutcome::kGuided && !cameras_.empty()) {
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
  report_.render_node = own_;
  report_.cameras =
      base::quantity::ProductCount(static_cast<std::uint32_t>(cameras_.size()));
  report_.images = windows_;
  started_ = std::chrono::steady_clock::now();
  progress_ = std::make_unique<base::diagnostic::ProgressPhase>(
      name_, "passes",
      std::uint64_t{contract::pass::kLearningRounds.Value()} *
          PassesOfRound().Value());
  if (!member.HasFitDevice()) {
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
  tracing_parts_.Restart(now_);
  const contract::pass::LightSampleCount most = MostSamplesOfRound();
  if (const contract::pass::LightSampleCount sent(samples_.size() +
                                                  chunk->samples.size());
      sent > most) {
    return std::unexpected(Fault(std::format(
        "{} light samples of round {}, more than the {} that its passes make",
        sent, round_, most)));
  }
  for (const contract::pass::LightSample& sample : chunk->samples) {
    samples_.push_back(BridgeSampleOf(sample));
  }
  if (chunk->part == network::protocol::ChunkPart::kLast) {
    StartTraining();
  }
  return {};
}

std::expected<std::optional<network::protocol::SmallImageMessage>, Fault>
FrameLearning::SmallImage(const Member& member,
                          std::span<const std::byte> payload) {
  auto chunk = network::protocol::ReadSmallImage(payload);
  if (!chunk.has_value()) {
    return std::unexpected(Fault(chunk.error().message()));
  }
  if (images_ != contract::pass::ImageUse::kDisplay ||
      member.figures.number != own_ || chunk->frame != frame_) {
    UMBRA_LOG_DEBUG(kCluster, "a small image of frame {} of {} dropped",
                    chunk->frame, member.Name());
    return std::nullopt;
  }
  tracing_parts_.Restart(now_);
  auto image = small_image_.Add(*std::move(chunk));
  if (!image.has_value()) {
    return std::unexpected(Fault(image.error().message()));
  }
  return *std::move(image);
}

std::expected<Released, Error> FrameLearning::Advance(
    Members& members, std::chrono::steady_clock::time_point now) {
  now_ = now;
  if (stage_ == Stage::kAwaiting) {
    CheckOwnComing(members);
  }
  if (stage_ == Stage::kTracing) {
    CheckTracing(members);
  }
  if (failed_.has_value()) {
    return std::unexpected(*failed_);
  }
  if (stage_ != Stage::kTraining) {
    return Released::kNo;
  }
  std::optional<Training> result;
  {
    const std::scoped_lock lock(mutex_);
    result = std::exchange(result_, std::nullopt);
  }
  if (!result.has_value()) {
    return Released::kNo;
  }
  training_.join();
  const Released released = Trained(*std::move(result), members);
  if (failed_.has_value()) {
    return std::unexpected(*failed_);
  }
  return released;
}

void FrameLearning::Announce(Member& member, Members& members) const {
  if (stage_ != Stage::kDone || report_.outcome == GuidingOutcome::kStopped) {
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
  GuidingReport report = report_;
  if (started_.has_value() && ended_.has_value()) {
    report.learning = *ended_ - *started_;
  }
  return report;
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
  End(GuidingOutcome::kStopped);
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

void FrameLearning::CheckTracing(const Members& members) {
  if (tracing_parts_.Judge(now_) != HangWatch::Verdict::kHung) {
    return;
  }
  const Member* const UMBRA_NULLABLE own = members.Find(own_);
  Fail(Error(ErrorCode::kUnavailable,
             std::format("{}, which learns the field, sent no light sample of "
                         "round {} for {} s",
                         own != nullptr ? own->Name() : "the own render node",
                         round_, kHang.count())));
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
  tracing_ = std::chrono::steady_clock::now();
  tracing_parts_.Restart(now_);
  members.Send(*own, network::protocol::LearnRound{
                         .frame = frame_,
                         .round = round,
                         .products = cameras_,
                         .images = images_,
                     });
}

void FrameLearning::StartTraining() {
  stage_ = Stage::kTraining;
  report_.trace += std::chrono::steady_clock::now() - tracing_;
  report_.rounds += contract::pass::RoundCount(1);
  report_.passes += PassesOfRound();
  report_.samples += contract::pass::LightSampleCount(samples_.size());
  progress_->Add(PassesOfRound().Value());
  UMBRA_LOG_DEBUG(kCluster, "train: frame {}, round {}, {} samples", frame_,
                  round_, samples_.size());
  training_ = std::jthread([this, samples = std::exchange(samples_, {})] {
    base::thread::ConfigureThread("training");
    const auto start = std::chrono::steady_clock::now();
    Training trained{.field = TrainField(field_, samples)};
    trained.time = std::chrono::steady_clock::now() - start;
    const std::scoped_lock lock(mutex_);
    result_ = std::move(trained);
  });
}

Released FrameLearning::Trained(Training training, Members& members) {
  report_.train += training.time;
  auto& trained = training.field;
  if (!trained.has_value()) {
    Fail(Error(
        trained.error().code(),
        std::format("the field did not train: {}", trained.error().message())));
    return Released::kNo;
  }
  if (trained->empty()) {
    // No sample so far carries light: nothing to guide toward (TrainField).
    UMBRA_LOG_WARNING(kCluster,
                      "Frame {} renders unguided: its learning phase found no "
                      "light",
                      frame_);
    report_.outcome = GuidingOutcome::kNoLight;
    Release(members, {});
    return Released::kYes;
  }
  if (round_.Value() + 1 < contract::pass::kLearningRounds.Value()) {
    SendForRound(members, *std::move(trained));
    Learn(contract::pass::RoundIndex(round_.Value() + 1), members);
    return Released::kNo;
  }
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
  report_.regions = openpgl::RegionsOf(rendering_);
  report_.field_bytes = base::quantity::Bytes(rendering_.size());
  End(report_.outcome);
  const auto start = std::chrono::steady_clock::now();
  for (Member* const member : members.accepted()) {
    if (member->IsLive()) {
      Announce(*member, members);
      report_.sent_to += base::quantity::RenderNodeCount(1);
    }
  }
  report_.send = std::chrono::steady_clock::now() - start;
  UMBRA_LOG_DEBUG(kCluster, "field: frame {}, {}, to {} render nodes", frame_,
                  report_.field_bytes, report_.sent_to);
  static_cast<void>(progress_->Finish({
      {.value = report_.samples.Value(), .noun = "samples"},
      {.value = std::uint64_t{report_.regions.Value()}, .noun = "regions"},
      {.value = report_.field_bytes, .noun = ""},
  }));
}

contract::pass::LightSampleCount FrameLearning::MostSamplesOfRound() const {
  // The pixels of every camera's small image. They are the scene's numbers,
  // and no message's: an image whose film the coordinator node holds has far
  // fewer pixels than their count holds.
  base::quantity::PixelCount pixels;
  for (const contract::product::PixelWindow& window : windows_) {
    pixels += contract::film::PixelsIn(window);
  }
  // A pass traces one path through each pixel, and a path keeps
  // kMostSampledBounces light samples at most.
  return contract::pass::LightSampleCount(
      pixels.Value() * contract::pass::kLearningPasses.Value() *
      contract::pass::kMostSampledBounces);
}

base::quantity::PassCount FrameLearning::PassesOfRound() const {
  return base::quantity::PassCount(contract::pass::kLearningPasses.Value() *
                                   static_cast<std::uint32_t>(cameras_.size()));
}

void FrameLearning::End(GuidingOutcome outcome) {
  stage_ = Stage::kDone;
  report_.outcome = outcome;
  ended_ = std::chrono::steady_clock::now();
}

}  // namespace umbra::coordinator::run
