// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node finds what is left of a run.
// src/coordinator/run/run_start.h gives the works a frame may have.
//
// 1. Read the header of every checkpoint in the run directory. Refuse the run
//    unless each is of this run, and of a frame of it.
// 2. A frame without a checkpoint is finished when the image of each of its
//    products is there. Otherwise the run renders it.
// 3. A frame with a checkpoint renders on, unless every product has the passes
//    that the run asks for.
// 4. When they all do, compare the images with the checkpoint. An image says
//    how many passes it holds (include/umbra/coordinator/image/product_file.h).
//    Write the images again when one is missing or holds fewer. Do so too when
//    the checkpoint holds every pass of the frame, which finishes it.

#include "run_start.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "product_frame_state.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"
#include "umbra/coordinator/checkpoint/resume.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/coordinator/image/product_file.h"
#include "umbra/coordinator/run/coordinator_node.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::core::Error;
using ::umbra::contract::product::RenderProduct;

// The headers of the checkpoints of a run, by the index of their frame.
using HeadersByFrame =
    std::map<base::quantity::FrameIndex, checkpoint::CheckpointFrame>;

// Reads the header of the checkpoint `file` into `headers`. Fails as StartOf
// does.
std::expected<void, Error> ReadHeader(
    const std::filesystem::path& file, const RunRequest& request,
    const checkpoint::CheckpointIdentity& identity, HeadersByFrame& headers) {
  auto stored = checkpoint::ReadCheckpointHeader(file.string());
  if (!stored.has_value()) {
    return std::unexpected(NotResumable(stored.error().message()));
  }
  if (auto same = checkpoint::CheckSameRun(*stored, identity);
      !same.has_value()) {
    return std::unexpected(NotResumable(same.error().message()));
  }
  const auto frame = checkpoint::FrameOfCheckpoint(
      *stored,
      base::quantity::FrameCount(
          static_cast<std::uint32_t>(request.time_codes.size())),
      [&request](base::quantity::FrameIndex index) {
        return request.time_codes.at(index.Position());
      });
  if (!frame.has_value()) {
    return std::unexpected(NotResumable(frame.error().message()));
  }
  const std::string name =
      directory::CheckpointFileName(stored->frame.time_code);
  if (file.filename() != name) {
    return std::unexpected(NotResumable(
        std::format("'{}' holds the frame of '{}'", file.string(), name)));
  }
  headers.emplace(*frame, std::move(stored->frame));
  return {};
}

// The headers of every checkpoint in the run directory of `request`. Fails as
// StartOf does.
std::expected<HeadersByFrame, Error> ReadHeaders(
    const RunRequest& request, const checkpoint::CheckpointIdentity& identity) {
  const auto files = directory::CheckpointsIn(request.directory);
  if (!files.has_value()) {
    return std::unexpected(files.error());
  }
  HeadersByFrame headers;
  for (const std::filesystem::path& file : *files) {
    if (auto read = ReadHeader(file, request, identity, headers);
        !read.has_value()) {
      return std::unexpected(read.error());
    }
  }
  return headers;
}

// Whether the image of `product` is on the disk.
bool HasImage(const RenderProduct& product) {
  std::error_code error;
  return std::filesystem::is_regular_file(product.file, error);
}

// The work of a frame of `products` whose checkpoint is `held`.
FrameWork WorkOf(const RunRequest& request,
                 const std::vector<RenderProduct>& products,
                 const checkpoint::CheckpointFrame& held) {
  // Resume refuses a checkpoint of other products, once the frame renders.
  if (held.products.size() != products.size()) {
    return FrameWork::kRender;
  }
  bool whole = true;
  bool shown = true;
  for (std::size_t index = 0; index < products.size(); ++index) {
    const base::quantity::SampleCount samples =
        products.at(index).samples_per_pixel;
    const base::quantity::PassCount passes =
        checkpoint::LeastPassesOf(held.products.at(index));
    if (passes < PassesAsked(samples, request.to_pass)) {
      return FrameWork::kRender;
    }
    whole = whole && passes >= base::quantity::PassesOf(samples);
    const auto written = image::PassesInFile(products.at(index).file);
    shown = shown && written.has_value() && *written >= passes;
  }
  return whole || !shown ? FrameWork::kWrite : FrameWork::kHeld;
}

// Logs where the resumed run of `request` goes on: at the first frame of
// `start` that it renders from a checkpoint of `headers`.
void LogResume(const RunRequest& request, const RunStartAt& start,
               const HeadersByFrame& headers) {
  const auto first = std::ranges::find_if(headers, [&start](const auto& held) {
    return start.frames.at(held.first.Position()).work == FrameWork::kRender;
  });
  if (first == headers.end()) {
    UMBRA_LOG_INFO(kCluster, "Resuming the run in '{}'", request.directory);
    return;
  }
  const checkpoint::CheckpointFrame& frame = first->second;
  UMBRA_LOG_INFO(kCluster,
                 "Resuming the run in '{}' from its checkpoint, at {}, which "
                 "holds {}",
                 request.directory,
                 frame.time_code.has_value()
                     ? std::format("frame {}", *frame.time_code)
                     : std::string("the default time"),
                 HeldPasses(frame));
}

}  // namespace

std::set<std::string> RunStartAt::Checkpoints() const {
  std::set<std::string> found;
  for (const FrameStart& frame : frames) {
    if (!frame.checkpoint.empty()) {
      found.insert(frame.checkpoint);
    }
  }
  return found;
}

std::expected<RunStartAt, Error> StartOf(
    const RunRequest& request, const ProductsByFrame& products,
    const checkpoint::CheckpointIdentity& identity) {
  RunStartAt start{.frames = std::vector<FrameStart>(products.size())};
  if (!request.checkpoints.has_value() ||
      request.checkpoints->start == RunStart::kNew) {
    return start;
  }
  const auto headers = ReadHeaders(request, identity);
  if (!headers.has_value()) {
    return std::unexpected(headers.error());
  }
  for (base::quantity::FrameIndex frame; frame.Position() < products.size();
       ++frame) {
    FrameStart& frame_start = start.frames.at(frame.Position());
    const std::vector<RenderProduct>& images = products.at(frame.Position());
    const auto held = headers->find(frame);
    if (held == headers->end()) {
      frame_start.work = std::ranges::all_of(images, HasImage)
                             ? FrameWork::kFinished
                             : FrameWork::kRender;
      continue;
    }
    frame_start.work = WorkOf(request, images, held->second);
    frame_start.checkpoint =
        (std::filesystem::path(request.directory) /
         directory::CheckpointFileName(held->second.time_code))
            .string();
  }
  LogResume(request, start, *headers);
  return start;
}

void LogCheckpointSpace(const RunRequest& request,
                        const ProductsByFrame& products,
                        const RunStartAt& start) {
  if (!request.checkpoints.has_value()) {
    return;
  }
  std::uint32_t unfinished = 0;
  base::quantity::Bytes space;
  for (base::quantity::FrameIndex frame; frame.Position() < products.size();
       ++frame) {
    const std::vector<RenderProduct>& images = products.at(frame.Position());
    if (start.frames.at(frame.Position()).work != FrameWork::kRender ||
        std::ranges::all_of(images, [&request](const RenderProduct& image) {
          return PassesAsked(image.samples_per_pixel, request.to_pass) >=
                 base::quantity::PassesOf(image.samples_per_pixel);
        })) {
      continue;
    }
    // A frame whose products cannot be laid out fails as its turn comes.
    const auto states = ProductFramesOf(images, frame);
    if (!states.has_value()) {
      continue;
    }
    ++unfinished;
    for (const auto& state : *states) {
      space +=
          base::quantity::Bytes(state->layout.floats.Value() * sizeof(float));
    }
  }
  if (unfinished > 0) {
    UMBRA_LOG_INFO(kCluster,
                   "The checkpoints of the {} {} left unfinished may take up "
                   "to {} in '{}'",
                   unfinished, unfinished == 1 ? "frame" : "frames", space,
                   request.directory);
  }
}

}  // namespace umbra::coordinator::run
