// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The report's line: the schema's version and the run's identity, then the
// members of the frame's report as the coordinator builds them
// (include/umbra/coordinator/frame_report.h), serialized by
// umbra::ext::json into one line of compact JSON. The line of one frame,
// wrapped and cut short here for reading:
//
//   {"schema": 2,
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
//                                                 "seconds": 72.0,
//                                                 "waiting_seconds": 0.2}],
//                                   "waiting_seconds": 0.2}],
//                      "film_wait_seconds": 0.0, "system": {...},
//                      "scene_file_system": null}]}
//
// The schema's version is 2: a frame's figures are the coordinator's and
// its render nodes', each render node's under `render_nodes`, where version
// 1 had the local render's, and its remote ones beside them. A render node lost
// during the frame carries `lost: true` and only what the coordinator
// measured of it. The hints the frame fired come last, under `hints`, each
// with its rule, the render node it is about, if any, the figures it read,
// its finding and its remedy; a healthy frame writes no `hints` member.

#include "stats_report.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "umbra/coordinator/frame_report.h"
#include "umbra/core/error.h"
#include "umbra/ext/json/json.h"
#include "umbra/render/report_json.h"

namespace umbra {

namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::ext::json::Member;
using ::umbra::ext::json::Object;
using ::umbra::ext::json::Value;

// The version of the schema the lines follow, which the README documents.
constexpr int kSchema = 2;

// The run's identity.
Value RunOf(const RunIdentity& run) {
  return Object{
      {.name = "umbra", .value = run.umbra},
      {.name = "commit", .value = render::TextOrNull(run.commit)},
      {.name = "scene", .value = run.scene},
      {.name = "settings", .value = run.settings},
  };
}

// The line of `report`, of the run `run`.
Value LineOf(const RunIdentity& run, const coordinator::FrameReport& report) {
  Object members{
      {.name = "schema", .value = kSchema},
      {.name = "run", .value = RunOf(run)},
  };
  for (Member& member : coordinator::FrameLineOf(report)) {
    members.push_back(std::move(member));
  }
  return members;
}

// Writes all of `bytes` to `file`, the report at `path`. write(2) may write
// less than asked, to a pipe or a full disk, or be interrupted by a signal
// before writing anything; the rest is written again until every byte is in
// the file. Fails with kUnavailable, naming the file and the cause, when it
// cannot.
std::expected<void, Error> WriteAll(int file, std::string_view bytes,
                                    std::string_view path) {
  while (!bytes.empty()) {
    const auto written = ::write(file, bytes.data(), bytes.size());
    if (written < 0 && errno != EINTR) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("cannot write the stats file '{}': {}", path,
                            std::generic_category().message(errno))));
    }
    if (written > 0) {
      bytes.remove_prefix(static_cast<std::size_t>(written));
    }
  }
  return {};
}

}  // namespace

std::expected<StatsReport, Error> StatsReport::Open(std::string_view path,
                                                    ReportStart start) {
  const std::string file_path(path);
  constexpr int kMode = 0644;
  // O_APPEND has every write(2) go to the file's end, after its lines.
  const int flags = O_WRONLY | O_CREAT | O_CLOEXEC |
                    (start == ReportStart::kAppend ? O_APPEND : O_TRUNC);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open is variadic.
  const int file = open(file_path.c_str(), flags, kMode);
  if (file < 0) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot open the stats file '{}': {}", file_path,
                          std::generic_category().message(errno))));
  }
  return StatsReport(file, file_path);
}

StatsReport::StatsReport(int file, std::string path)
    : file_(file), path_(std::move(path)) {}

StatsReport::StatsReport(StatsReport&& other) noexcept
    : file_(std::exchange(other.file_, -1)), path_(std::move(other.path_)) {}

StatsReport& StatsReport::operator=(StatsReport&& other) noexcept {
  if (this != &other) {
    if (file_ >= 0) {
      close(file_);
    }
    file_ = std::exchange(other.file_, -1);
    path_ = std::move(other.path_);
  }
  return *this;
}

StatsReport::~StatsReport() {
  if (file_ >= 0) {
    close(file_);
  }
}

std::expected<void, Error> StatsReport::Write(
    const RunIdentity& run, const coordinator::FrameReport& report) {
  auto line = ext::json::Serialize(LineOf(run, report));
  if (!line.has_value()) {
    return std::unexpected(Error(
        line.error().code(), std::format("cannot write the stats file '{}': {}",
                                         path_, line.error().message())));
  }
  line->push_back('\n');
  return WriteAll(file_, *line, path_);
}

}  // namespace umbra
