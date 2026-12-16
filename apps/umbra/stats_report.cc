// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A frame's file: the schema's version and the run's identity, then the
// members of the frame's report as the coordinator builds them
// (include/umbra/coordinator/frame_report.h), serialized by
// umbra::ext::json into one line of compact JSON and a newline. The file of
// one frame, wrapped and cut short here for reading:
//
//   {"schema": 3,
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
//                      "film_wait_seconds": 0.0, "system": {...},
//                      "scene_file_system": null}]}
//
// The schema's version is 3: each frame is a file of its own,
// `stats.<frame>.json` beside its images, where version 2 was a line of
// `stats.jsonl`, one file for the run; its object is the same. Version 2
// made a frame's figures the coordinator's and its render nodes', each
// render node's under `render_nodes`, where version 1 had the local
// render's, and its remote ones beside them. A render node lost during the
// frame carries `lost: true` and only what the coordinator measured of it.
// The hints the frame fired come last, under `hints`, each with its rule,
// the render node it is about, if any, the figures it read, its finding and
// its remedy; a healthy frame writes no `hints` member.
//
// The file is written to `<name>.tmp` beside it, closed, then renamed to
// its name: rename(2) within a directory replaces the name in one step
// (POSIX), so the name is either the whole of an earlier file or the whole
// of this one. A temporary file that cannot be written is removed.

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

#include "umbra/coordinator/frame_report.h"
#include "umbra/core/error.h"
#include "umbra/ext/json/json.h"
#include "umbra/render/outputs.h"
#include "umbra/render/report_json.h"

namespace umbra {

namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::ext::json::Member;
using ::umbra::ext::json::Object;
using ::umbra::ext::json::Value;

// The version of the schema the lines follow, which
// apps/umbra/diagnostics.md documents.
constexpr int kSchema = 3;

// The error of a report file that cannot be written, for the errno
// `number`: kUnavailable, naming the file.
Error CannotWrite(const std::filesystem::path& path, int number) {
  return {ErrorCode::kUnavailable,
          std::format("cannot write the stats file '{}': {}", path.string(),
                      std::generic_category().message(number))};
}

// The run's identity.
Value RunOf(const RunIdentity& run) {
  return Object{
      {.name = "umbra", .value = run.umbra},
      {.name = "commit", .value = render::TextOrNull(run.commit)},
      {.name = "scene", .value = run.scene},
      {.name = "settings", .value = run.settings},
  };
}

// The object of `report`, of the run `run`.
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
// less than asked, to a full disk, or be interrupted by a signal before
// writing anything; the rest is written again until every byte is in the
// file. Fails with kUnavailable, naming the file and the cause, when it
// cannot.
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

// Writes `bytes` to a new file at `path`, mode 0644, closed on exec,
// replacing the file there. Fails with kUnavailable, naming the file and
// the cause, when it cannot be created, written or closed.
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

std::string StatsFileName(std::optional<double> time_code) {
  if (!time_code.has_value()) {
    return "stats.json";
  }
  return std::format("stats.{}.json", render::FrameNumber(*time_code));
}

std::expected<void, Error> StatsReport::Write(
    const RunIdentity& run, const coordinator::FrameReport& report) const {
  const std::filesystem::path path =
      directory_ / StatsFileName(report.time_code);
  auto text = ext::json::Serialize(LineOf(run, report));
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
