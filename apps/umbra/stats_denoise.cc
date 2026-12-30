// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` lays out the figures of the denoise. See
// apps/umbra/stats_denoise.h.

#include "stats_denoise.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "stats_fields.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/diagnostic/word_list.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/denoise/denoise_plan.h"
#include "umbra/denoise/denoise_stats.h"

namespace umbra::stats {
namespace {

using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;
using ::umbra::denoise::DenoisedFrame;
using ::umbra::denoise::FrameState;

// The name of the frame of `frame`, as FrameName gives it.
std::string NameOf(const DenoisedFrame& frame) {
  return frame.time_code.has_value() ? std::format("{}", *frame.time_code)
                                     : std::string("default");
}

// What one product's entries sum up to.
struct ProductDenoise {
  // The product, as messages name it.
  std::string product;
  // How many of its frames are denoised.
  std::uint64_t frames = 0;
  // How many of them were not finished.
  std::uint64_t unfinished = 0;
  // Their times, summed.
  Seconds time{};
  // The kinds of device that denoised them, each once, in the order met.
  std::vector<std::string_view> devices;
};

// The entries of `frames` summed by product, in the order the products come.
std::vector<ProductDenoise> ByProduct(std::span<const DenoisedFrame> frames) {
  std::vector<ProductDenoise> products;
  for (const DenoisedFrame& frame : frames) {
    auto found =
        std::ranges::find(products, frame.product, &ProductDenoise::product);
    if (found == products.end()) {
      products.push_back({
          .product = frame.product,
          .frames = 0,
          .unfinished = 0,
          .time = {},
          .devices = {},
      });
      found = std::prev(products.end());
    }
    ++found->frames;
    if (frame.state == FrameState::kUnfinished) {
      ++found->unfinished;
    }
    found->time += frame.time;
    const std::string_view device =
        contract::metric::DeviceKindName(frame.device);
    if (!std::ranges::contains(found->devices, device)) {
      found->devices.push_back(device);
    }
  }
  return products;
}

// The line of `product`, after its name: "24 frames, 2 not finished, 1 min
// 2 s, cpu".
std::string ProductLine(const ProductDenoise& product) {
  return Joined({
      Counted(product.frames, "frame", "frames"),
      product.unfinished == 0
          ? std::string("all finished")
          : std::format("{} not finished", product.unfinished),
      Duration(product.time),
      base::diagnostic::WordList(product.devices),
  });
}

}  // namespace

std::vector<DenoisedFrame> FrameEntries(std::span<const DenoisedFrame> frames,
                                        std::string_view name) {
  std::vector<DenoisedFrame> chosen;
  for (const DenoisedFrame& frame : frames) {
    if (NameOf(frame) == name) {
      chosen.push_back(frame);
    }
  }
  return chosen;
}

std::string DenoiseText(std::span<const DenoisedFrame> frames) {
  if (frames.empty()) {
    return {};
  }
  Lines lines(MarkStyle::kNone);
  lines.Add(0, "Denoise");
  for (const ProductDenoise& product : ByProduct(frames)) {
    lines.Add(1, product.product, ProductLine(product));
  }
  return lines.Take();
}

std::string FrameDenoiseText(std::span<const DenoisedFrame> frames) {
  if (frames.empty()) {
    return {};
  }
  Lines lines(MarkStyle::kNone);
  lines.Add(0, "Denoise");
  for (const DenoisedFrame& frame : frames) {
    lines.Add(
        1, frame.product,
        Joined({
            Duration(frame.time),
            std::string(contract::metric::DeviceKindName(frame.device)),
            frame.state == FrameState::kUnfinished ? std::string("not finished")
                                                   : std::string("finished"),
        }));
  }
  return lines.Take();
}

Value WithDenoise(const Value& joined, std::span<const DenoisedFrame> frames) {
  const auto* const members = std::get_if<Object>(&joined.data());
  Object object = members == nullptr ? Object() : *members;
  object.push_back(
      {.name = "denoise", .value = denoise::DenoisedFramesArray(frames)});
  return object;
}

}  // namespace umbra::stats
