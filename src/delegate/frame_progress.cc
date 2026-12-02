// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the checkpoint of a frame in progress is taken; what it holds is in
// include/umbra/delegate/checkpoint.h.
//
// 1. Under the lock, it raises a copy request of every product rendering,
//    of every frame in progress.
// 2. Without the lock, it waits, polling every few milliseconds, until each
//    device to wait for has a copy that answers the request, or its render
//    has returned, or the product has ended. A device copies its film after
//    the batch it is rendering, so the wait lasts about one batch.
// 3. Under the lock again, it builds the checkpoint: a product rendered
//    copies its render buffers and the passes they hold; the product still
//    rendering merges its devices' copies into new means, each read under
//    its film's lock with the ranges of its passes, so that the ranges are
//    exactly the passes the means average (device::MergeFilms); any other
//    product has means of 0 and no pass. With no frame in progress, it is
//    the frame asked for, with the products of the frame begun last, none
//    started.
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
#include <deque>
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
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/image.h"
#include "umbra/device/pass_ranges.h"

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

std::uint64_t FrameProgress::BeginFrame(std::optional<double> frame,
                                        std::vector<ProgressProduct> products) {
  const std::scoped_lock lock(mutex_);
  InProgress& begun = frames_.emplace_back();
  begun.number = begun_++;
  begun.frame = frame;
  begun.entries.reserve(products.size());
  for (const ProgressProduct& product : products) {
    begun.entries.push_back({
        .product = product,
        .stage = Stage::kPending,
        .ranges = {},
        .buffers = {},
        .rendering = std::nullopt,
        .serial = 0,
    });
  }
  last_ = std::move(products);
  return begun.number;
}

FrameProgress::Entry* UMBRA_NULLABLE FrameProgress::Find(std::uint64_t frame,
                                                         std::size_t index) {
  for (InProgress& in_progress : frames_) {
    if (in_progress.number == frame && index < in_progress.entries.size()) {
      return &in_progress.entries.at(index);
    }
  }
  return nullptr;
}

void FrameProgress::BeginProduct(std::uint64_t frame, std::size_t index,
                                 const RenderingProduct& rendering) {
  const std::scoped_lock lock(mutex_);
  Entry* const UMBRA_NULLABLE entry = Find(frame, index);
  if (entry == nullptr) {
    return;
  }
  entry->stage = Stage::kRendering;
  entry->rendering = rendering;
  entry->serial = ++serial_;
}

void FrameProgress::EndProduct(std::uint64_t frame, std::size_t index,
                               std::optional<device::PassRanges> ranges,
                               std::vector<std::span<const float>> buffers) {
  const std::scoped_lock lock(mutex_);
  Entry* const UMBRA_NULLABLE entry = Find(frame, index);
  if (entry == nullptr) {
    return;
  }
  entry->rendering.reset();
  if (!ranges.has_value()) {
    entry->stage = Stage::kPending;
    return;
  }
  entry->stage = Stage::kRendered;
  entry->ranges = *std::move(ranges);
  entry->buffers = std::move(buffers);
}

void FrameProgress::EndFrame() {
  const std::scoped_lock lock(mutex_);
  if (!frames_.empty()) {
    frames_.pop_front();
  }
}

void FrameProgress::SetFiles(std::vector<std::string> files) {
  const std::scoped_lock lock(mutex_);
  files_ = std::move(files);
}

std::vector<CheckpointFrame> FrameProgress::Checkpoint(
    std::optional<double> frame, const std::stop_token& stop) {
  {
    const std::scoped_lock lock(mutex_);
    if (begun_ == 0) {
      return {};
    }
  }
  if (const std::vector<Raised> raised = Raise(); !raised.empty()) {
    while (!stop.stop_requested() && !IsAnswered(raised)) {
      std::this_thread::sleep_for(kPoll);
    }
  }
  std::vector<CheckpointFrame> checkpoint = Build(frame);
  std::vector<std::string> files;
  {
    const std::scoped_lock lock(mutex_);
    files = files_;
  }
  std::vector<FileStamp> stamps;
  stamps.reserve(files.size());
  for (const std::string& file : files) {
    stamps.push_back(StampOf(file));
  }
  for (CheckpointFrame& in_progress : checkpoint) {
    in_progress.files = stamps;
  }
  return checkpoint;
}

std::vector<FrameProgress::Raised> FrameProgress::Raise() {
  const std::scoped_lock lock(mutex_);
  std::vector<Raised> raised;
  for (const InProgress& in_progress : frames_) {
    const std::vector<Raised> in_frame = RaiseIn(in_progress);
    raised.insert(raised.end(), in_frame.begin(), in_frame.end());
  }
  return raised;
}

std::vector<FrameProgress::Raised> FrameProgress::RaiseIn(
    const InProgress& in_progress) {
  std::vector<Raised> raised;
  std::size_t index = 0;
  for (const Entry& entry : in_progress.entries) {
    if (entry.rendering.has_value()) {
      raised.push_back({
          .frame = in_progress.number,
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
    const Entry* const UMBRA_NULLABLE entry = Find(one.frame, one.index);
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

std::vector<CheckpointFrame> FrameProgress::Build(std::optional<double> frame) {
  const std::scoped_lock lock(mutex_);
  std::vector<CheckpointFrame> checkpoint;
  if (frames_.empty()) {
    CheckpointFrame& next = checkpoint.emplace_back(CheckpointFrame{
        .frame = frame,
        .products = {},
        .files = {},
    });
    next.products.reserve(last_.size());
    for (const ProgressProduct& product : last_) {
      next.products.push_back(Empty(product));
    }
    return checkpoint;
  }
  for (const InProgress& in_progress : frames_) {
    checkpoint.push_back(CheckpointOf(in_progress));
  }
  return checkpoint;
}

CheckpointFrame FrameProgress::CheckpointOf(const InProgress& in_progress) {
  CheckpointFrame out{
      .frame = in_progress.frame,
      .products = {},
      .files = {},
  };
  out.products.reserve(in_progress.entries.size());
  for (const Entry& entry : in_progress.entries) {
    CheckpointProduct& product =
        out.products.emplace_back(Empty(entry.product));
    product.file = entry.product.file;
    if (entry.stage == Stage::kRendered) {
      CopyRendered(entry.buffers, entry.ranges, product);
    } else if (entry.stage == Stage::kRendering &&
               entry.rendering.has_value()) {
      MergeRendering(*entry.rendering, product);
    }
  }
  return out;
}

}  // namespace umbra::delegate::internal
