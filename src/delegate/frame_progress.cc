// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the checkpoint of a frame in progress is taken; what it holds is in
// include/umbra/delegate/checkpoint.h.
//
// 1. Under the lock, it raises a copy request of the product rendering, if
//    the frame asked for is the one in progress and a product renders.
// 2. Without the lock, it waits, polling every few milliseconds, until each
//    device to wait for has a copy that answers the request, or its render
//    has returned, or the product has ended. A device copies its film after
//    the batch it is rendering, so the wait lasts about one batch.
// 3. Under the lock again, it builds the checkpoint: a product rendered
//    copies its render buffers and the passes they hold; the product still
//    rendering merges its devices' copies into new means, each read under
//    its film's lock with the ranges of its passes, so that the ranges are
//    exactly the passes the means average (device::MergeFilms); any other
//    product has means of 0 and no pass. A frame that has not started is
//    its products before, none started.
// 4. Without the lock, it reads the size and modification time of every
//    file the devices hold.

#include "frame_progress.h"

// stat and its struct are POSIX's.
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/device.h"
#include "umbra/device/image.h"

namespace umbra::delegate::internal {
namespace {

// How often a checkpoint looks whether the devices have copied their films:
// short beside a batch, long beside a look.
constexpr std::chrono::milliseconds kPoll{5};

// The values of `product`'s var `var` over its data window.
std::size_t ValuesOf(const ProgressProduct& product, const ProgressVar& var) {
  return static_cast<std::size_t>(product.data_size.at(0)) *
         static_cast<std::size_t>(product.data_size.at(1)) * var.channels;
}

// `product` as a checkpoint holds it, with means of 0, no pass and no
// file.
CheckpointProduct Empty(const ProgressProduct& product) {
  CheckpointProduct out{
      .file = {},
      .resolution = product.resolution,
      .data_origin = product.data_origin,
      .data_size = product.data_size,
      .samples_per_pixel = product.samples_per_pixel,
      .ranges = {},
      .vars = {},
  };
  out.vars.reserve(product.vars.size());
  for (const ProgressVar& var : product.vars) {
    out.vars.push_back({
        .name = var.name,
        .channels = var.channels,
        .means = std::vector<float>(ValuesOf(product, var), 0.0F),
    });
  }
  return out;
}

// Copies into `product`'s vars the render buffers of `entry`, which hold
// the means of `ranges`.
void CopyRendered(std::span<const std::span<const float>> buffers,
                  const device::PassRanges& ranges,
                  CheckpointProduct& product) {
  for (const auto& [var, buffer] : std::views::zip(product.vars, buffers)) {
    std::ranges::copy(buffer.first(std::min(buffer.size(), var.means.size())),
                      var.means.begin());
  }
  product.ranges = ranges;
}

// Merges into `product`'s vars the copies of the films of `rendering`, with
// the ranges of the passes they hold.
void MergeRendering(const RenderingProduct& rendering,
                    CheckpointProduct& product) {
  std::vector<device::FilmVar> vars;
  vars.reserve(product.vars.size());
  for (CheckpointVar& var : product.vars) {
    vars.push_back({
        .source = device::VarSource::kColor,
        .pixels = var.means,
        .channels = var.channels,
    });
  }
  device::MergeFilms(rendering.films, *rendering.layout, vars, &product.ranges);
}

// The stamp of the file at `path`: its size and modification time, both 0
// when it cannot be read.
FileStamp StampOf(const std::string& path) {
  struct stat status{};
  if (stat(path.c_str(), &status) != 0) {
    return {.path = path, .bytes = 0, .modified_ns = 0};
  }
  constexpr std::int64_t kNanosecondsPerSecond = 1'000'000'000;
  return {
      .path = path,
      .bytes = static_cast<std::uint64_t>(status.st_size),
      .modified_ns = (static_cast<std::int64_t>(status.st_mtim.tv_sec) *
                      kNanosecondsPerSecond) +
                     static_cast<std::int64_t>(status.st_mtim.tv_nsec),
  };
}

}  // namespace

void FrameProgress::BeginFrame(std::optional<double> frame,
                               std::vector<ProgressProduct> products) {
  const std::scoped_lock lock(mutex_);
  state_ = FrameState::kStarted;
  frame_ = frame;
  entries_.clear();
  entries_.reserve(products.size());
  for (ProgressProduct& product : products) {
    entries_.push_back({
        .product = std::move(product),
        .stage = Stage::kPending,
        .ranges = {},
        .buffers = {},
        .rendering = std::nullopt,
        .serial = 0,
    });
  }
}

void FrameProgress::BeginProduct(std::size_t index,
                                 const RenderingProduct& rendering) {
  const std::scoped_lock lock(mutex_);
  if (index >= entries_.size()) {
    return;
  }
  Entry& entry = entries_.at(index);
  entry.stage = Stage::kRendering;
  entry.rendering = rendering;
  entry.serial = ++serial_;
}

void FrameProgress::EndProduct(std::size_t index,
                               std::optional<device::PassRanges> ranges,
                               std::vector<std::span<const float>> buffers) {
  const std::scoped_lock lock(mutex_);
  if (index >= entries_.size()) {
    return;
  }
  Entry& entry = entries_.at(index);
  entry.rendering.reset();
  if (!ranges.has_value()) {
    entry.stage = Stage::kPending;
    return;
  }
  entry.stage = Stage::kRendered;
  entry.ranges = *std::move(ranges);
  entry.buffers = std::move(buffers);
}

void FrameProgress::EndFrame() {
  const std::scoped_lock lock(mutex_);
  state_ = FrameState::kEnded;
  for (Entry& entry : entries_) {
    entry.stage = Stage::kPending;
    entry.buffers.clear();
    entry.rendering.reset();
  }
}

void FrameProgress::SetFiles(std::vector<std::string> files) {
  const std::scoped_lock lock(mutex_);
  files_ = std::move(files);
}

std::optional<CheckpointFrame> FrameProgress::Checkpoint(
    std::optional<double> frame, const std::stop_token& stop) {
  {
    const std::scoped_lock lock(mutex_);
    if (entries_.empty()) {
      return std::nullopt;
    }
  }
  if (const std::vector<Raised> raised = Raise(frame); !raised.empty()) {
    while (!stop.stop_requested() && !IsAnswered(raised)) {
      std::this_thread::sleep_for(kPoll);
    }
  }
  CheckpointFrame checkpoint = Build(frame);
  std::vector<std::string> files;
  {
    const std::scoped_lock lock(mutex_);
    files = files_;
  }
  checkpoint.files.reserve(files.size());
  for (const std::string& file : files) {
    checkpoint.files.push_back(StampOf(file));
  }
  return checkpoint;
}

std::vector<FrameProgress::Raised> FrameProgress::Raise(
    std::optional<double> frame) {
  const std::scoped_lock lock(mutex_);
  std::vector<Raised> raised;
  if (state_ != FrameState::kStarted || frame_ != frame) {
    return raised;
  }
  std::size_t index = 0;
  for (const Entry& entry : entries_) {
    if (entry.rendering.has_value()) {
      raised.push_back({
          .index = index,
          .serial = entry.serial,
          .request = entry.rendering->copies->Raise(),
      });
    }
    ++index;
  }
  return raised;
}

bool FrameProgress::IsAnswered(std::span<const Raised> raised) {
  const std::scoped_lock lock(mutex_);
  // Each product still rendering of those raised, with its request: one
  // that has ended copies nothing more.
  std::vector<std::pair<const RenderingProduct*, std::uint64_t>> rendering;
  rendering.reserve(raised.size());
  for (const Raised& one : raised) {
    const Entry* const UMBRA_NULLABLE entry =
        one.index < entries_.size() ? &entries_.at(one.index) : nullptr;
    if (entry != nullptr && entry->rendering.has_value() &&
        entry->serial == one.serial) {
      rendering.emplace_back(&*entry->rendering, one.request);
    }
  }
  return std::ranges::all_of(rendering, [](const auto& product) {
    return IsAnswered(*product.first, product.second);
  });
}

bool FrameProgress::IsAnswered(const RenderingProduct& rendering,
                               std::uint64_t request) {
  return std::ranges::all_of(
      std::views::zip(rendering.films, rendering.devices),
      [request](const auto& pair) {
        const auto& [film, device] = pair;
        // A device that has not begun copies nothing until it does, and its
        // film holds no pass until then.
        return device.wait == DeviceWait::kSkipped ||
               !device.begun.load(std::memory_order_acquire) ||
               device.done.load(std::memory_order_acquire) ||
               film.request() >= request;
      });
}

CheckpointFrame FrameProgress::Build(std::optional<double> frame) {
  const std::scoped_lock lock(mutex_);
  const bool started = state_ == FrameState::kStarted && frame_ == frame;
  CheckpointFrame checkpoint{.frame = frame, .products = {}, .files = {}};
  checkpoint.products.reserve(entries_.size());
  for (const Entry& entry : entries_) {
    CheckpointProduct& product =
        checkpoint.products.emplace_back(Empty(entry.product));
    if (!started) {
      continue;
    }
    product.file = entry.product.file;
    if (entry.stage == Stage::kRendered) {
      CopyRendered(entry.buffers, entry.ranges, product);
    } else if (entry.stage == Stage::kRendering &&
               entry.rendering.has_value()) {
      MergeRendering(*entry.rendering, product);
    }
  }
  return checkpoint;
}

}  // namespace umbra::delegate::internal
