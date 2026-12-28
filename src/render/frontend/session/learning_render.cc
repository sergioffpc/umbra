// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How LearningRender (src/render/frontend/session/learning_render.h) cuts a
// round into units, shares them among the devices, adds up the small images
// for a display, and hands each device its field.

#include "learning_render.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/backend/guiding/field_arrays.h"

namespace umbra::render::frontend::session {
namespace {

using base::core::Error;
using base::core::ErrorCode;
using contract::pass::GuidanceStep;

// The one var of a unit in a round for a display: the color, as X, Y, Z and
// alpha.
constexpr std::array<contract::product::FilmVar, 1> kColor = {
    contract::product::FilmVar{
        .source = contract::product::VarSource::kColor,
        .pixels = {},
        .channels = contract::pass::kSmallImageChannels,
    },
};

// The floats of the sums of a small image over `window`.
std::size_t FloatsOver(const contract::product::PixelWindow& window) {
  return static_cast<std::size_t>(std::max(window.width(), 0)) *
         static_cast<std::size_t>(std::max(window.height(), 0)) *
         contract::pass::kSmallImageChannels.Value();
}

// The bands of whole rows of `window`, each of at most kBandPixels pixels, or
// of one row when a row holds more.
std::vector<contract::product::PixelWindow> BandsOf(
    const contract::product::PixelWindow& window) {
  std::vector<contract::product::PixelWindow> bands;
  if (window.IsEmpty()) {
    return bands;
  }
  const std::int32_t rows = std::max<std::int32_t>(
      1, static_cast<std::int32_t>(kBandPixels) / window.width());
  for (std::int32_t top = window.first.y(); top < window.end.y(); top += rows) {
    bands.push_back({
        .first = {window.first.x(), top},
        .end = {window.end.x(), std::min(top + rows, window.end.y())},
    });
  }
  return bands;
}

}  // namespace

std::expected<void, Error> LearningRender::Guide(
    device::pipeline::Device& device) {
  contract::pass::StepCount done;
  // The bytes of the field that the device holds, once it has been handed
  // one in this frame.
  std::optional<const std::byte*> held;
  while (true) {
    const GuidanceStep step = guidance_->Await(done);
    done = step.number;
    if (step.kind == GuidanceStep::Kind::kStop) {
      return device.Guide(nullptr);
    }
    if (auto handed = HandIfOther(device, step.field, held);
        !handed.has_value() || step.kind == GuidanceStep::Kind::kRender) {
      return handed;
    }
    if (auto traced = Trace(device, step); !traced.has_value()) {
      guidance_->Stop();
      return traced;
    }
  }
}

std::expected<void, Error> LearningRender::HandIfOther(
    device::pipeline::Device& device, std::span<const std::byte> field,
    std::optional<const std::byte*>& held) {
  if (held == field.data()) {
    return {};
  }
  held = field.data();
  return HandField(device, field);
}

std::expected<void, Error> LearningRender::Trace(
    device::pipeline::Device& device, const GuidanceStep& step) {
  if (const auto unknown =
          std::ranges::find_if(step.products,
                               [this](base::quantity::ProductIndex product) {
                                 return product.Position() >= renders_.size();
                               });
      unknown != step.products.end()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("a round of the learning phase names product {}, of {}",
                    *unknown, renders_.size())));
  }
  Round& round = RoundOf(step);
  while (true) {
    const std::size_t taken =
        round.next.fetch_add(1, std::memory_order_relaxed);
    if (taken >= round.units.size()) {
      return {};
    }
    if (auto traced = TraceUnit(device, step, round, round.units.at(taken));
        !traced.has_value()) {
      return traced;
    }
  }
}

std::expected<void, Error> LearningRender::TraceUnit(
    device::pipeline::Device& device, const GuidanceStep& step, Round& round,
    const Unit& unit) {
  auto samples = TraceAndAdd(device, step, unit);
  if (!samples.has_value()) {
    return std::unexpected(std::move(samples.error()));
  }
  const std::size_t units = round.units.size();
  // The units traced so far, this one included. Each device sends its
  // samples before it counts its unit, so the device that counts the last
  // unit says the round is traced after every sample is sent.
  const std::size_t traced = round.done.load(std::memory_order_relaxed) + 1;
  guidance_->Send(step.round, *std::move(samples),
                  base::quantity::PassCount(static_cast<std::uint32_t>(
                      traced * round.passes.Value() / units)));
  if (round.done.fetch_add(1, std::memory_order_acq_rel) + 1 == units) {
    SendImages(step);
    guidance_->Traced(step.round, round.passes);
  }
  return {};
}

std::expected<std::vector<contract::pass::LightSample>, Error>
LearningRender::TraceAndAdd(device::pipeline::Device& device,
                            const GuidanceStep& step, const Unit& unit) {
  const base::quantity::PassIndex pass =
      contract::pass::LearningPass(step.round, unit.pass);
  const contract::product::PixelWindow& band = unit.frame.image.window;
  const auto pixels = static_cast<std::size_t>(band.width()) *
                      static_cast<std::size_t>(band.height());
  // The unit's film: the count plane, then the color plane, in a round for a
  // display.
  std::vector<float> film;
  if (!unit.frame.vars.empty()) {
    film.resize(pixels + FloatsOver(band));
  }
  auto samples = device.Learn(
      unit.frame, {.first = pass, .end = pass + base::quantity::PassCount(1)},
      film);
  if (!samples.has_value() || film.empty()) {
    return samples;
  }
  const std::span<const float> colors = std::span(film).subspan(pixels);
  const std::scoped_lock lock(mutex_);
  SmallImage& image = images_.at(unit.product.Value());
  // The band holds whole rows of the small image, so its colors continue
  // the image's sums from the band's first row on.
  const std::size_t first = FloatsOver({
      .first = image.window.first,
      .end = {image.window.end.x(), band.first.y()},
  });
  std::ranges::transform(colors, std::span(image.sums).subspan(first),
                         std::span(image.sums).subspan(first).begin(),
                         std::plus<>());
  return samples;
}

void LearningRender::SendImages(const GuidanceStep& step) {
  if (step.images != contract::pass::ImageUse::kDisplay) {
    return;
  }
  for (const base::quantity::ProductIndex product : step.products) {
    guidance_->Show(step.round, product, MeansAfterRound(product));
  }
}

std::vector<float> LearningRender::MeansAfterRound(
    base::quantity::ProductIndex product) {
  const std::scoped_lock lock(mutex_);
  SmallImage& image = images_.at(product.Value());
  image.passes += contract::pass::kLearningPasses;
  const auto passes = static_cast<float>(image.passes.Value());
  std::vector<float> means;
  means.reserve(image.sums.size());
  std::ranges::transform(image.sums, std::back_inserter(means),
                         [passes](float sum) { return sum / passes; });
  return means;
}

LearningRender::Round& LearningRender::RoundOf(const GuidanceStep& step) {
  const std::scoped_lock lock(mutex_);
  std::unique_ptr<Round>& round = rounds_[step.number.Value()];
  if (round == nullptr) {
    round = MakeRound(step);
  }
  return *round;
}

std::unique_ptr<LearningRender::Round> LearningRender::MakeRound(
    const GuidanceStep& step) {
  auto round = std::make_unique<Round>();
  for (const base::quantity::ProductIndex product : step.products) {
    contract::product::FrameParameters frame =
        *renders_.subspan(product.Position(), 1).front().frame;
    frame.image = contract::pass::LearningImage(frame.image);
    frame.vars = {};
    frame.copies = nullptr;
    if (step.images == contract::pass::ImageUse::kDisplay) {
      frame.vars = kColor;
      images_.try_emplace(
          product.Value(),
          SmallImage{
              .window = frame.image.window,
              .sums = std::vector<float>(FloatsOver(frame.image.window), 0.0F),
              .passes = {},
          });
    }
    for (const contract::product::PixelWindow& band :
         BandsOf(frame.image.window)) {
      frame.image.window = band;
      AddPasses(*round, frame, product);
    }
    round->passes += contract::pass::kLearningPasses;
  }
  return round;
}

void LearningRender::AddPasses(Round& round,
                               const contract::product::FrameParameters& frame,
                               base::quantity::ProductIndex product) {
  for (base::quantity::PassIndex pass;
       pass.Position() < contract::pass::kLearningPasses.Value(); ++pass) {
    round.units.push_back({.frame = frame, .pass = pass, .product = product});
  }
}

std::expected<const backend::guiding::FieldArrays * UMBRA_NULLABLE, Error>
LearningRender::FieldOf(std::span<const std::byte> bytes) {
  if (bytes.empty()) {
    return nullptr;
  }
  const std::scoped_lock lock(mutex_);
  if (const auto read = fields_.find(bytes.data()); read != fields_.end()) {
    return &read->second;
  }
  auto arrays = backend::guiding::FieldArrays::Read(
      bytes, base::bridge::openpgl::kLargestKappa);
  if (!arrays.has_value()) {
    return std::unexpected(std::move(arrays.error()));
  }
  return &fields_.emplace(bytes.data(), *std::move(arrays)).first->second;
}

std::expected<void, Error> LearningRender::HandField(
    device::pipeline::Device& device, std::span<const std::byte> bytes) {
  const auto field = FieldOf(bytes);
  if (!field.has_value()) {
    guidance_->Stop();
    return std::unexpected(Error(
        field.error().code(), std::format("the guiding field does not read: {}",
                                          field.error().message())));
  }
  // A device that cannot copy the field halts the render, which stops the
  // phase (ProductEvents::Guide).
  return device.Guide(*field);
}

}  // namespace umbra::render::frontend::session
