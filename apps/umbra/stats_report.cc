// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a frame's file is built and written. See apps/umbra/stats_report.h
// for the report.
//
// The file holds the schema's version and the run's identity first. Then
// come the members of the frame's report, as the coordinator node builds them
// (include/umbra/coordinator/run/frame_report.h). umbra::base::bridge::json
// serializes it into one line of compact JSON, and a newline ends it. Here is
// the file of one frame, wrapped and cut short for reading:
//
//   {"schema": 1,
//    "run": {"umbra": "0.1.0", "commit": "a027d35c41f2", "scene": "shot.usda",
//            "settings": "/Render/Settings"},
//    "frame": 1001, "seconds": 78.6, "end_seconds": 79.1,
//    "render_seconds": 72.0, "peak_rss_bytes": 1052266987,
//    "products": [{"file": "beauty.exr", "pixels": 2073600,
//                  "render": {"samples_per_pixel": 512, "films": 84},
//                  "denoise": {"seconds": 0.845, ...},
//                  "write": {"seconds": 0.096, ...}}],
//    "render_nodes": [{"number": 1, "host": "render-01", "passes": 512,
//                      "films": 84, "received_bytes": 696729600,
//                      "rate": 7.1, "passes_returned": 0,
//                      "load": {"seconds": 0.412, ...},
//                      "seconds": 78.4, "peak_rss_bytes": 10522669875,
//                      "sync": {"seconds": 2.31, ...},
//                      "commit_seconds": 3.12,
//                      "devices": [{"name": "cpu0", "kind": "cpu",
//                                   "fit": "fits", "commit": {...},
//                                   "passes": 512,
//                                   "products": [{"passes": 512,
//                                                 "batches": 705,
//                                                 "batch_seconds": 0.102,
//                                                 "seconds": 72.0,
//                                                 "waiting_seconds": 0.2}],
//                                   "waiting_seconds": 0.2}],
//                      "film_wait_seconds": 0.0, "aside_wait_seconds": 0.0,
//                      "system": {...},
//                      "scene_file_system": null,
//                      "scene_file_system_kind": null}]}
//
// The schema's version is 1. A frame's figures are the coordinator node's and
// its render nodes'. Each render node's figures are under `render_nodes`.
// A render node lost during the frame holds `lost: true`, and only what
// the coordinator node measured of it.
//
// The hints that the frame fired come last, under `hints`. Each hint holds:
// - its rule;
// - the render node it is about, if any;
// - the figures it read;
// - its finding and its remedy.
// A healthy frame writes no `hints` member.
//
// 1. The file is written to `<name>.tmp` beside it, and closed.
// 2. The temporary file is renamed to the file's name. rename(2) within a
//    directory replaces the name in one step (POSIX). So the name holds
//    either the whole of an earlier file or the whole of this one.
// 3. A temporary file that cannot be written or renamed is removed.

#include "stats_report.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/report_json.h"
#include "umbra/contract/product/outputs.h"
#include "umbra/coordinator/run/frame_report.h"

namespace umbra {

namespace {

using ::umbra::base::bridge::json::Member;
using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The error for a report file that cannot be written, with errno `number`.
// It is kUnavailable, and names the file.
Error CannotWrite(const std::filesystem::path& path, int number) {
  return {ErrorCode::kUnavailable,
          std::format("cannot write the stats file '{}': {}", path.string(),
                      std::generic_category().message(number))};
}

// The run's identity, as the `run` member of the file.
Value RunOf(const RunIdentity& run) {
  // The file holds the build as text, its commit abbreviated.
  const base::core::Build build = base::core::Abbreviated(run.build);
  return Object{
      {.name = "umbra", .value = build.version},
      {.name = "commit", .value = contract::metric::TextOrNull(build.commit)},
      {.name = "scene", .value = run.scene},
      {.name = "settings", .value = run.settings},
  };
}

// The whole object of the file for `report`, of the run `run`.
Value LineOf(const RunIdentity& run,
             const coordinator::run::FrameReport& report) {
  Object members{
      {.name = "schema", .value = kStatsSchema},
      {.name = "run", .value = RunOf(run)},
  };
  for (Member& member : coordinator::run::FrameLineOf(report)) {
    members.push_back(std::move(member));
  }
  return members;
}

// Writes all of `bytes` to `file`, the report at `path`. write(2) may write
// less than asked, such as to a full disk. A signal may interrupt it before
// it writes anything. The loop writes the rest until every byte is in the
// file. Fails with kUnavailable, naming the file and the cause, when a write
// fails.
std::expected<void, Error> WriteAll(int file, std::string_view bytes,
                                    const std::filesystem::path& path) {
  while (!bytes.empty()) {
    const auto written = ::write(file, bytes.data(), bytes.size());
    if (written < 0 && errno != EINTR) {
      return std::unexpected(CannotWrite(path, errno));
    }
    if (written > 0) {
      bytes.remove_prefix(static_cast<std::size_t>(written));
    }
  }
  return {};
}

// Writes `bytes` to a new file at `path`, with mode 0644 and closed on
// exec. It replaces the file there. Fails with kUnavailable, naming the
// file and the cause, when the file cannot be created, written or closed.
std::expected<void, Error> WriteFile(const std::filesystem::path& path,
                                     std::string_view bytes) {
  constexpr int kMode = 0644;
  constexpr int kFlags = O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open is variadic.
  const int file = open(path.c_str(), kFlags, kMode);
  if (file < 0) {
    return std::unexpected(CannotWrite(path, errno));
  }
  auto written = WriteAll(file, bytes, path);
  // close(2) reports a write that failed late, on a network file system.
  if (close(file) != 0 && written.has_value()) {
    written = std::unexpected(CannotWrite(path, errno));
  }
  return written;
}

}  // namespace

std::string StatsFileName(std::optional<base::quantity::TimeCode> time_code) {
  if (!time_code.has_value()) {
    return "stats.json";
  }
  return std::format("stats.{}.json",
                     contract::product::FrameNumber(*time_code));
}

std::expected<void, Error> StatsReport::Write(
    const RunIdentity& run, const coordinator::run::FrameReport& report) const {
  const std::filesystem::path path =
      directory_ / StatsFileName(report.time_code);
  auto text = base::bridge::json::Serialize(LineOf(run, report));
  if (!text.has_value()) {
    return std::unexpected(
        Error(text.error().code(),
              std::format("cannot write the stats file '{}': {}", path.string(),
                          text.error().message())));
  }
  text->push_back('\n');
  std::filesystem::path temporary = path;
  temporary += ".tmp";
  std::error_code error;
  if (auto written = WriteFile(temporary, *text); !written.has_value()) {
    std::filesystem::remove(temporary, error);
    return written;
  }
  std::filesystem::rename(temporary, path, error);
  if (error != std::error_code()) {
    std::filesystem::remove(temporary, error);
    return std::unexpected(CannotWrite(path, error.value()));
  }
  return {};
}

}  // namespace umbra
