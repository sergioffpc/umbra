// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the checkpoint of the frames in progress is taken; what it holds is in
// include/umbra/delegate/checkpoint.h.
//
// 1. Under each frame's lock in turn, it raises a copy request of every
//    product rendering, of every frame in progress.
// 2. Holding no lock, it waits on each frame's bell in turn, until each
//    device to wait for has a copy that answers the request, or its render
//    has returned, or the product, or its frame, has ended: each of those
//    rings the bell. A frame found answered is not looked at again while
//    the next is waited for: a device that begins a product meanwhile adds
//    only the passes its copy holds (step 3). A device copies
//    its film after the batch it is rendering, so the wait lasts about one
//    batch.
// 3. Under each frame's lock in turn, it builds the checkpoint: a product
//    rendered copies its render buffers and the passes they hold; the
//    product still rendering merges its devices' copies into new means,
//    each read under its film's lock with the ranges of its passes, so that
//    the ranges are exactly the passes the means average
//    (device::MergeFilms); any other product has means of 0 and no pass. A
//    frame that ended meanwhile is left out: its buffers may be gone. With
//    no frame in progress, it is the frame asked for, with the products of
//    the frame begun last, none started.
// 4. Holding no lock, it reads the size and modification time of every
//    file the devices hold.

#include "frame_progress.h"

// stat and its struct are POSIX's.
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "umbra/core/bell.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/image.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::delegate::internal {
namespace {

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

// Waits on `progress`'s bell until the wait for every one of `raised` is
// over (FrameProgress::IsAnswered), or until `stop`, which rings the bell.
void AwaitAnswered(FrameProgress& progress,
                   std::span<const FrameProgress::Raised> raised,
                   const std::stop_token& stop) {
  core::Bell& answers = progress.answers();
  const std::stop_callback woken(stop, [&answers] { answers.Ring(); });
  for (;;) {
    // Read before the look, so that an answer the look misses ends the
    // wait at once.
    const std::uint32_t seen = answers.rings();
    if (stop.stop_requested() || progress.IsAnswered(raised)) {
      return;
    }
    answers.AwaitRingAfter(seen);
  }
}

}  // namespace

FrameProgress::FrameProgress(std::optional<double> frame,
                             std::vector<ProgressProduct> products)
    : frame_(frame) {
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

FrameProgress::Entry* UMBRA_NULLABLE FrameProgress::Find(std::size_t index) {
  if (frame_stage_ == FrameStage::kEnded || index >= entries_.size()) {
    return nullptr;
  }
  return &entries_.at(index);
}

void FrameProgress::BeginProduct(std::size_t index,
                                 const RenderingProduct& rendering) {
  const std::scoped_lock lock(mutex_);
  Entry* const UMBRA_NULLABLE entry = Find(index);
  if (entry == nullptr) {
    return;
  }
  entry->stage = Stage::kRendering;
  entry->rendering = rendering;
  entry->serial = ++serial_;
}

void FrameProgress::EndProduct(std::size_t index,
                               std::optional<device::PassRanges> ranges,
                               std::vector<std::span<const float>> buffers) {
  const std::scoped_lock lock(mutex_);
  Entry* const UMBRA_NULLABLE entry = Find(index);
  if (entry == nullptr) {
    return;
  }
  entry->rendering.reset();
  // A checkpoint waits for the product no more.
  answers_.Ring();
  if (!ranges.has_value()) {
    entry->stage = Stage::kPending;
    return;
  }
  entry->stage = Stage::kRendered;
  entry->ranges = *std::move(ranges);
  entry->buffers = std::move(buffers);
}

void FrameProgress::End() {
  const std::scoped_lock lock(mutex_);
  frame_stage_ = FrameStage::kEnded;
  // What the entries view goes with the frame.
  entries_.clear();
  answers_.Ring();
}

std::vector<FrameProgress::Raised> FrameProgress::Raise() {
  const std::scoped_lock lock(mutex_);
  std::vector<Raised> raised;
  if (frame_stage_ == FrameStage::kEnded) {
    return raised;
  }
  std::size_t index = 0;
  for (const Entry& entry : entries_) {
    if (entry.rendering.has_value()) {
      raised.push_back({
          .index = index,
          .serial = entry.serial,
          .request =
              entry.rendering->copies->Raise(device::CopyAsker::kCheckpoint),
      });
    }
    ++index;
  }
  return raised;
}

bool FrameProgress::IsAnswered(std::span<const Raised> raised) {
  const std::scoped_lock lock(mutex_);
  // Find requires mutex_, which the thread-safety analysis does not see held
  // inside a lambda.
  // NOLINTNEXTLINE(readability-use-anyofallof): needs mutex_, see above.
  for (const Raised& one : raised) {
    // A product that has ended copies nothing more.
    const Entry* const UMBRA_NULLABLE entry = Find(one.index);
    if (entry != nullptr && entry->rendering.has_value() &&
        entry->serial == one.serial &&
        !IsAnswered(*entry->rendering, one.request)) {
      return false;
    }
  }
  return true;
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

std::optional<CheckpointFrame> FrameProgress::Checkpoint() const {
  const std::scoped_lock lock(mutex_);
  if (frame_stage_ == FrameStage::kEnded) {
    return std::nullopt;
  }
  CheckpointFrame out{
      .frame = frame_,
      .products = {},
      .files = {},
  };
  out.products.reserve(entries_.size());
  for (const Entry& entry : entries_) {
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

void AwaitCopies(std::span<const std::shared_ptr<FrameProgress>> frames,
                 const std::stop_token& stop) {
  std::vector<std::vector<FrameProgress::Raised>> raised;
  raised.reserve(frames.size());
  for (const std::shared_ptr<FrameProgress>& progress : frames) {
    raised.push_back(progress->Raise());
  }
  for (const auto& [progress, requests] : std::views::zip(frames, raised)) {
    if (!requests.empty()) {
      AwaitAnswered(*progress, requests, stop);
    }
  }
}

std::vector<CheckpointFrame> CheckpointOf(
    std::span<const std::shared_ptr<FrameProgress>> frames,
    const std::vector<ProgressProduct>* UMBRA_NULLABLE last,
    std::span<const std::string> files, std::optional<double> frame) {
  if (last == nullptr) {
    return {};
  }
  std::vector<CheckpointFrame> checkpoint;
  for (const std::shared_ptr<FrameProgress>& progress : frames) {
    if (std::optional<CheckpointFrame> in_progress = progress->Checkpoint();
        in_progress.has_value()) {
      checkpoint.push_back(*std::move(in_progress));
    }
  }
  if (checkpoint.empty()) {
    CheckpointFrame& next = checkpoint.emplace_back(CheckpointFrame{
        .frame = frame,
        .products = {},
        .files = {},
    });
    next.products.reserve(last->size());
    for (const ProgressProduct& product : *last) {
      next.products.push_back(Empty(product));
    }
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

}  // namespace umbra::delegate::internal
