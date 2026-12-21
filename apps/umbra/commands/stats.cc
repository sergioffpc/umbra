// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` chooses what to show of a run. See
// apps/umbra/commands/stats.h.
//
// 1. Check the options: one run, a --node that is a number, and no --node
//    with --json or --compare.
// 2. Read the run's stats files.
// 3. Choose the frames: the one of --frame, or all of them.
// 4. With --compare, read the base run too, and choose its frames alike.
// 5. Print them: as JSON with --json, as one frame's detail when there is
//    one frame, or as the run's totals. --node needs one frame. With
//    --compare, print the comparison instead (apps/umbra/stats_compare.h).

#include "commands/stats.h"

#include <charconv>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string_view>
#include <system_error>
#include <vector>

#include "command_line.h"
#include "commands/command.h"
#include "stats_compare.h"
#include "stats_files.h"
#include "stats_view.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"

namespace umbra::commands {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::stats::FrameFile;

// How `umbra stats` writes the figures.
enum class StatsOutput : std::uint8_t {
  // As text for a person, one figure a line.
  kText,
  // As one JSON object for a script, from --json.
  kJson,
};

// What `umbra stats` shows.
struct StatsRequest {
  // The run directory, or one stats file. It views argv.
  std::string_view run;
  // The frame of --frame, or empty for every frame. It views argv.
  std::string_view frame;
  // The render node of --node, or none for every one.
  std::optional<std::uint64_t> node;
  // How the figures are written.
  StatsOutput output = StatsOutput::kText;
  // The base run of --compare, or empty for none. It views argv.
  std::string_view base_run;
};

// A usage error of `umbra stats`, saying `message`.
Error StatsUsage(std::string_view message) {
  return {ErrorCode::kInvalidArgument, std::format("stats: {}", message)};
}

// The render node number `text` of --node. Fails with kInvalidArgument
// when it is not a whole number from 1.
std::expected<std::uint64_t, Error> ParseNode(std::string_view text) {
  // The whole text must be the number.
  std::uint64_t node = 0;
  const char* const first = std::to_address(text.begin());
  const char* const last = std::to_address(text.end());
  const auto [end, error] = std::from_chars(first, last, node);
  if (error != std::errc() || end != last || node == 0) {
    return std::unexpected(StatsUsage(std::format(
        "--node takes a render node's number, from 1, not '{}'", text)));
  }
  return node;
}

// Reads the run and options of `umbra stats`. Fails with kInvalidArgument
// when there is not exactly one run, --node is not a number, or --node
// comes with --json.
std::expected<StatsRequest, Error> ParseStats(const cli::ParsedCommand& stats) {
  if (stats.arguments().size() != 1) {
    return std::unexpected(
        StatsUsage("give one run directory, or one stats file"));
  }
  StatsRequest request{
      .run = stats.arguments().front(),
      .frame = stats.Value("frame"),
      .node = std::nullopt,
      .output =
          stats.Count("json") > 0 ? StatsOutput::kJson : StatsOutput::kText,
      .base_run = stats.Value("compare"),
  };
  if (stats.Count("compare") > 0 && request.base_run.empty()) {
    return std::unexpected(
        StatsUsage("--compare takes the base run's directory"));
  }
  if (stats.Count("node") > 0) {
    const auto node = ParseNode(stats.Value("node"));
    if (!node.has_value()) {
      return std::unexpected(node.error());
    }
    request.node = *node;
  }
  if (request.node.has_value() && request.output == StatsOutput::kJson) {
    return std::unexpected(
        StatsUsage("--json writes every render node; leave out --node"));
  }
  if (request.node.has_value() && !request.base_run.empty()) {
    return std::unexpected(StatsUsage(
        "--compare compares devices by name over the render nodes; leave "
        "out --node"));
  }
  return request;
}

// Prints the JSON of `frames`. Fails as the serializer does.
std::expected<void, Error> PrintJson(std::span<const FrameFile> frames) {
  const auto text = base::bridge::json::Serialize(stats::JoinedReport(frames));
  if (!text.has_value()) {
    return std::unexpected(text.error());
  }
  std::print("{}\n", *text);
  return {};
}

// Prints `frames`, as `request` asks. Fails with kInvalidArgument for a
// --node with several frames, or a render node the frame lacks.
std::expected<void, Error> PrintStats(const StatsRequest& request,
                                      std::span<const FrameFile> frames) {
  if (request.output == StatsOutput::kJson) {
    return PrintJson(frames);
  }
  if (frames.size() == 1) {
    const auto text = stats::FrameText(frames.front().report, request.node);
    if (!text.has_value()) {
      return std::unexpected(text.error());
    }
    std::print("{}", *text);
    return {};
  }
  if (request.node.has_value()) {
    return std::unexpected(StatsUsage(
        "--node shows one frame; choose it with --frame in a run of several"));
  }
  std::print("{}", stats::RunText(frames));
  return {};
}

// Prints the comparison of `current` with `base`, as `request` asks.
// Fails with kInvalidArgument when the runs share no frame.
std::expected<void, Error> PrintComparison(const StatsRequest& request,
                                           std::span<const FrameFile> base,
                                           std::span<const FrameFile> current) {
  if (request.output == StatsOutput::kJson) {
    const auto report = stats::ComparedReport(base, current);
    if (!report.has_value()) {
      return std::unexpected(report.error());
    }
    const auto text = base::bridge::json::Serialize(*report);
    if (!text.has_value()) {
      return std::unexpected(text.error());
    }
    std::print("{}\n", *text);
    return {};
  }
  const auto text = stats::CompareText(base, current);
  if (!text.has_value()) {
    return std::unexpected(text.error());
  }
  std::print("{}", *text);
  return {};
}

// The frames of `frames` that `frame` chooses: the one of that name, or
// all of them when `frame` is empty. Fails with kInvalidArgument, naming
// the frames there are, when none has the name.
std::expected<std::span<const FrameFile>, Error> Choose(
    std::span<const FrameFile> frames, std::string_view frame) {
  if (frame.empty()) {
    return frames;
  }
  const auto found = stats::FindFrame(frames, frame);
  if (!found.has_value()) {
    return std::unexpected(found.error());
  }
  return frames.subspan(*found, 1);
}

// Reads the run at `path`, then keeps the frames that `frame` chooses.
// Fails as ReadStats and Choose do.
std::expected<std::vector<FrameFile>, Error> ReadChosen(
    std::string_view path, std::string_view frame) {
  auto frames = stats::ReadStats(std::filesystem::path(path));
  if (!frames.has_value()) {
    return std::unexpected(frames.error());
  }
  const auto chosen = Choose(*frames, frame);
  if (!chosen.has_value()) {
    return std::unexpected(chosen.error());
  }
  return std::vector<FrameFile>(chosen->begin(), chosen->end());
}

// Prints what `request` asks, of its run, or of its run compared with its base.
std::expected<void, Error> Show(const StatsRequest& request) {
  const auto current = ReadChosen(request.run, request.frame);
  if (!current.has_value()) {
    return std::unexpected(current.error());
  }
  if (request.base_run.empty()) {
    return PrintStats(request, *current);
  }
  const auto base = ReadChosen(request.base_run, request.frame);
  if (!base.has_value()) {
    return std::unexpected(base.error());
  }
  return PrintComparison(request, *base, *current);
}

}  // namespace

int Stats(const cli::ParsedCommand& stats) {
  const auto request = ParseStats(stats);
  if (!request.has_value()) {
    return UsageError(request.error());
  }
  if (auto shown = Show(*request); !shown.has_value()) {
    return Refused(shown.error());
  }
  return kExitSuccess;
}

}  // namespace umbra::commands
