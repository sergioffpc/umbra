// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a frame's stats file is built and written. What the file is, and why it
// is renamed into place, is in apps/umbra/stats_report.h.
//
// The object. The version of the schema and the identity of the run come first.
// Then come the members of the frame's report, as the coordinator node builds
// them (include/umbra/coordinator/run/frame_report.h). The file is one line of
// compact JSON (include/umbra/base/bridge/json/json.h), and a newline ends it.
// Here is the file of one frame, broken into lines. Some members are left out,
// or cut short to `...`:
//
//   {"schema": 1,
//    "run": {"umbra": "0.1.0", "commit": "a027d35c41f2",
//            "build_type": "Release", "scene": "shot.usda",
//            "settings": "/Render/Settings"},
//    "frame": 1001, "seconds": 78.6, "end_seconds": 79.1,
//    "render_seconds": 72.0, "peak_rss_bytes": 1052266987,
//    "products": [{"file": "beauty.exr", "pixels": 2073600,
//                  "lit_pixels": 1988412,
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
//                      "film_wait_seconds": 0.0,
//                      "system": {...},
//                      "scene_file_system": null,
//                      "scene_file_system_kind": null}]}
//
// Figures of a render node are under `render_nodes`, and all others are the
// coordinator node's. A render node that was lost during the frame has `lost:
// true`, and only what the coordinator node measured of it.
//
// The hints come last, under `hints`, when the frame fired any
// (include/umbra/contract/metric/hints.h). Each hint holds:
// - its rule;
// - the render node and the device it is about, if any;
// - the figures it read;
// - its finding and its remedy.
//
// Writing the file:
// 1. Write the text to `<name>.tmp` beside the file, and close it.
// 2. Rename it to the file's name. Inside one directory, rename(2) replaces the
//    name in one step (POSIX).
// 3. If either step fails, remove the temporary file.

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
      {.name = "build_type", .value = run.build_type},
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

// Writes all of `bytes` to `file`, the open file at `path`. One write(2) may
// not be enough: it may write only a part, such as when the disk fills up, and
// a signal may interrupt it before it writes anything. So the loop writes what
// is left until nothing is. Fails with kUnavailable, naming the file and the
// cause, when a write fails.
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

// Writes `bytes` to the file at `path`. A file that is there loses its
// contents. The owner may read and write a new file, and everyone else may read
// it (mode 0644). A program that umbra starts meanwhile does not inherit the
// open file (O_CLOEXEC). Fails with kUnavailable, naming the file and the
// cause, when the file cannot be created, written or closed.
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
  // On a network file system, a write may fail only when the data reaches the
  // server. close(2) then reports it.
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
