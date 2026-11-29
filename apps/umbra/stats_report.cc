// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The report's line, built as a tree of umbra::ext::json values and
// serialized by it into one line of compact JSON. Each struct of the frame
// statistics has its own function here, which gives its object, so that a
// figure added to a struct is added to the report next to its siblings. The
// line of one frame, wrapped here for reading:
//
//   {"schema": 1,
//    "run": {"umbra": "0.1.0", "commit": "a027d35c41f2", "scene": "shot.usda",
//            "settings": "/Render/Settings",
//            "devices": [{"name": "cpu0", "model": "AMD Ryzen ..."}]},
//    "load": {"seconds": 0.412, "layers": 3, "prims": 1204,
//             "layer_bytes": 1288490, "fileless_layers": 1},
//    "frame": 1001, "seconds": 78.6, "peak_rss_bytes": 10522669875,
//    "sync": {"seconds": 2.31, "prims": 1204, "triangles": 18400000,
//             "host_copy_bytes": 1288490188, "host_copies": {...},
//             "prim_types": {"meshes": {"prims": 1180, "work_seconds": 77.1},
//                            ...},
//             "dicing": {"meshes": 31, "work_seconds": 35.9, ...}},
//    "commit": {"seconds": 3.12,
//               "devices": [{"name": "cpu0", "seconds": 0.334,
//                            "held_bytes": 1288490188,
//                            "copied_bytes": 325058560,
//                            "copy_seconds": 0.12,
//                            "structures_kept": 412,
//                            "structures_refit": 3,
//                            "structures_rebuilt": 1,
//                            "structures_seconds": 0.21,
//                            "top_level_instances": 1204,
//                            "top_level_seconds": 0.004}]},
//    "products": [{"file": "beauty.exr", "pixels": 2073600,
//                  "render": {"seconds": 72.0, "samples_per_pixel": 512},
//                  "merge": {"seconds": 0.038},
//                  "denoise": {"seconds": 0.845},
//                  "write": {"seconds": 0.096}}]}
//
// A product's pixels are its render's, which its denoise, when it has one,
// denoises all of. The commit's count of devices, and a product's count of
// files written, always one, are left out: the run lists the devices, and
// docs/adr/0023-phases-are-timed-and-reported.md gives the commit's
// `devices` and the write's fields to other figures.

#include "stats_report.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "umbra/core/error.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/session.h"
#include "umbra/device/commit_figures.h"
#include "umbra/ext/json/json.h"

namespace umbra {

namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::ext::json::Array;
using ::umbra::ext::json::Object;
using ::umbra::ext::json::Value;

// The version of the schema the lines follow, which the README documents.
constexpr int kSchema = 1;

// `text`, or null when it is empty.
Value TextOrNull(const std::string& text) {
  return text.empty() ? Value() : Value(text);
}

// A phase's time, in seconds.
Value Seconds(delegate::PhaseTime time) { return time.count(); }

// The frame's time code: an integer when it is one ("frame": 1001), else a
// number, and null for the default time.
Value FrameOf(std::optional<double> frame) {
  if (!frame.has_value()) {
    return {};
  }
  // Beyond 2^53 a double holds only integers, and those convert exactly.
  constexpr double kLargestExact = 9007199254740992.0;
  if (std::trunc(*frame) == *frame && std::abs(*frame) <= kLargestExact) {
    return static_cast<std::int64_t>(*frame);
  }
  return *frame;
}

// The run's identity, with the render settings prim of `settings_path`.
Value RunOf(const RunIdentity& run, const std::string& settings_path) {
  Array devices;
  devices.reserve(run.devices.size());
  for (const ReportDevice& device : run.devices) {
    devices.emplace_back(Object{
        {.name = "name", .value = device.name},
        {.name = "model", .value = TextOrNull(device.model)},
    });
  }
  return Object{
      {.name = "umbra", .value = run.umbra},
      {.name = "commit", .value = TextOrNull(run.commit)},
      {.name = "scene", .value = run.scene},
      {.name = "settings", .value = settings_path},
      {.name = "devices", .value = std::move(devices)},
  };
}

// The load of the stage: its time, its layers and the prims a render
// traverses, and the layers' bytes on disk.
Value LoadOf(const delegate::LoadStatistics& load) {
  return Object{
      {.name = "seconds", .value = Seconds(load.time)},
      {.name = "layers", .value = load.layers},
      {.name = "prims", .value = load.prims},
      {.name = "layer_bytes", .value = load.layer_bytes},
      {.name = "fileless_layers", .value = load.fileless_layers},
  };
}

// The syncs of one type of prim: their count and their summed work.
Value PrimSyncsOf(const delegate::PrimSyncStatistics& syncs) {
  return Object{
      {.name = "prims", .value = syncs.prims},
      {.name = "work_seconds", .value = Seconds(syncs.work)},
  };
}

// The syncs of each type of prim of `sync`.
Value PrimTypesOf(const delegate::SyncStatistics& sync) {
  return Object{
      {.name = "meshes", .value = PrimSyncsOf(sync.meshes)},
      {.name = "materials", .value = PrimSyncsOf(sync.materials)},
      {.name = "lights", .value = PrimSyncsOf(sync.lights)},
      {.name = "cameras", .value = PrimSyncsOf(sync.cameras)},
      {.name = "instancers", .value = PrimSyncsOf(sync.instancers)},
      {.name = "settings", .value = PrimSyncsOf(sync.settings)},
      {.name = "unsupported", .value = PrimSyncsOf(sync.unsupported)},
  };
}

// The dicings: the meshes, their work, wall and CPU time, and their
// triangles before and after.
Value DicingOf(const delegate::DicingStatistics& dicing) {
  return Object{
      {.name = "meshes", .value = dicing.meshes},
      {.name = "work_seconds", .value = Seconds(dicing.work)},
      {.name = "seconds", .value = Seconds(dicing.wall)},
      {.name = "cpu_seconds", .value = Seconds(dicing.cpu)},
      {.name = "cage_triangles", .value = dicing.cage_triangles},
      {.name = "triangles", .value = dicing.triangles},
  };
}

// The bytes of the host copies, by kind.
Value HostCopiesOf(const delegate::HostCopyStatistics& bytes) {
  return Object{
      {.name = "points_bytes", .value = bytes.points},
      {.name = "indices_bytes", .value = bytes.indices},
      {.name = "primvars_bytes", .value = bytes.primvars},
      {.name = "instances_bytes", .value = bytes.instances},
      {.name = "materials_bytes", .value = bytes.materials},
      {.name = "lights_bytes", .value = bytes.lights},
      {.name = "cameras_bytes", .value = bytes.cameras},
  };
}

// The sync: its time, the prims it counted, the triangles and bytes of the
// host copies, each type of prim's syncs, and the dicings.
Value SyncOf(const delegate::SyncStatistics& sync) {
  return Object{
      {.name = "seconds", .value = Seconds(sync.time)},
      {.name = "prims", .value = sync.prims},
      {.name = "triangles", .value = sync.triangles},
      {.name = "host_copy_bytes", .value = sync.host_copy_bytes},
      {.name = "host_copies", .value = HostCopiesOf(sync.host_copies)},
      {.name = "prim_types", .value = PrimTypesOf(sync)},
      {.name = "dicing", .value = DicingOf(sync.dicing)},
  };
}

// One device's commit: its name, its whole time, and its figures (see
// include/umbra/device/commit_figures.h).
Value DeviceCommitOf(const delegate::DeviceCommitStatistics& device) {
  const device::CommitFigures& figures = device.figures;
  const delegate::PhaseTime time =
      figures.copy_time + figures.structures_time + figures.top_level_time;
  return Object{
      {.name = "name", .value = device.name},
      {.name = "seconds", .value = Seconds(time)},
      {.name = "held_bytes", .value = figures.held_bytes},
      {.name = "copied_bytes", .value = figures.copied_bytes},
      {.name = "copy_seconds", .value = Seconds(figures.copy_time)},
      {.name = "structures_kept", .value = figures.structures_kept},
      {.name = "structures_refit", .value = figures.structures_refit},
      {.name = "structures_rebuilt", .value = figures.structures_rebuilt},
      {.name = "structures_seconds", .value = Seconds(figures.structures_time)},
      {.name = "top_level_instances", .value = figures.top_level_instances},
      {.name = "top_level_seconds", .value = Seconds(figures.top_level_time)},
  };
}

// The commit: its time, and each device's, in the devices' order.
Value CommitOf(const delegate::CommitStatistics& commit) {
  Array devices;
  devices.reserve(commit.by_device.size());
  for (const delegate::DeviceCommitStatistics& device : commit.by_device) {
    devices.emplace_back(DeviceCommitOf(device));
  }
  return Object{
      {.name = "seconds", .value = Seconds(commit.time)},
      {.name = "devices", .value = std::move(devices)},
  };
}

// One device's part of a product's render: its name, its passes and its
// time rendering.
Value DeviceRenderOf(const delegate::DeviceRenderStatistics& device) {
  return Object{
      {.name = "name", .value = device.name},
      {.name = "passes", .value = device.passes},
      {.name = "seconds", .value = Seconds(device.time)},
  };
}

// A product's render: its time, its samples per pixel, and each device's
// part, in the devices' order.
Value RenderOf(const delegate::RenderStatistics& render) {
  Array devices;
  devices.reserve(render.devices.size());
  for (const delegate::DeviceRenderStatistics& device : render.devices) {
    devices.emplace_back(DeviceRenderOf(device));
  }
  return Object{
      {.name = "seconds", .value = Seconds(render.time)},
      {.name = "samples_per_pixel", .value = render.samples_per_pixel},
      {.name = "devices", .value = std::move(devices)},
  };
}

// A product's merge of its films: its time, the films merged and the bytes
// they hold.
Value MergeOf(const delegate::MergeStatistics& merge) {
  return Object{
      {.name = "seconds", .value = Seconds(merge.time)},
      {.name = "films", .value = merge.films},
      {.name = "bytes", .value = merge.bytes},
  };
}

// A product's denoise: its time and where it ran.
Value DenoiseOf(const delegate::DenoiseStatistics& denoise) {
  return Object{
      {.name = "seconds", .value = Seconds(denoise.time)},
      {.name = "device", .value = denoise.device},
  };
}

// A product's write: its time, the file's bytes on disk, its vars and
// channels, and how its pixels are compressed.
Value WriteOf(const delegate::WriteStatistics& write) {
  return Object{
      {.name = "seconds", .value = Seconds(write.time)},
      {.name = "bytes", .value = write.bytes},
      {.name = "vars", .value = write.vars},
      {.name = "channels", .value = write.channels},
      {.name = "compression", .value = write.compression},
  };
}

// A product's phases; its denoise only when it denoised.
Value ProductOf(const delegate::ProductStatistics& product) {
  Object members{
      {.name = "file", .value = product.file},
      {.name = "pixels", .value = product.render.pixels},
      {.name = "render", .value = RenderOf(product.render)},
      {.name = "merge", .value = MergeOf(product.merge)},
  };
  if (product.denoise.has_value()) {
    members.push_back(
        {.name = "denoise", .value = DenoiseOf(*product.denoise)});
  }
  members.push_back({.name = "write", .value = WriteOf(product.write)});
  return members;
}

// The whole line of `frame`, in the order the README lists its fields.
Value LineOf(const RunIdentity& run, const std::string& settings_path,
             const delegate::LoadStatistics& load,
             const delegate::FrameStatistics& frame) {
  Array products;
  products.reserve(frame.products.size());
  for (const delegate::ProductStatistics& product : frame.products) {
    products.push_back(ProductOf(product));
  }
  return Object{
      {.name = "schema", .value = kSchema},
      {.name = "run", .value = RunOf(run, settings_path)},
      {.name = "load", .value = LoadOf(load)},
      {.name = "frame", .value = FrameOf(frame.frame)},
      {.name = "seconds", .value = Seconds(frame.time)},
      {.name = "peak_rss_bytes", .value = frame.peak_rss_bytes},
      {.name = "sync", .value = SyncOf(frame.sync)},
      {.name = "commit", .value = CommitOf(frame.commit)},
      {.name = "products", .value = std::move(products)},
  };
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

std::expected<StatsReport, Error> StatsReport::Open(std::string_view path) {
  const std::string file_path(path);
  constexpr int kMode = 0644;
  constexpr int kFlags = O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open is variadic.
  const int file = open(file_path.c_str(), kFlags, kMode);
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
    const RunIdentity& run, const delegate::Session& session) {
  auto line = ext::json::Serialize(LineOf(run, session.settings().path,
                                          session.load_statistics(),
                                          session.statistics()));
  if (!line.has_value()) {
    return std::unexpected(Error(
        line.error().code(), std::format("cannot write the stats file '{}': {}",
                                         path_, line.error().message())));
  }
  line->push_back('\n');
  return WriteAll(file_, *line, path_);
}

}  // namespace umbra
