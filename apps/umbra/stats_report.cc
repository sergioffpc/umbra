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
//            "devices": [{"name": "cpu0", "model": "AMD Ryzen ..."}],
//            "workers": [{"name": "render02",
//                         "devices": [{"name": "cpu0", "model": null}]}]},
//    "load": {"seconds": 0.412, "layers": 3, "prims": 1204,
//             "layer_bytes": 1288490, "fileless_layers": 1,
//             "blocked_seconds": 0.002, "major_faults": 12,
//             "read_bytes": 0, "written_bytes": 0},
//    "frame": 1001, "seconds": 78.6, "end_seconds": 79.1,
//    "peak_rss_bytes": 10522669875,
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
//                            "top_level_seconds": 0.004}],
//               "workers": [{"name": "render02", "sent_bytes": 3650722201,
//                            "received_bytes": 96, "network_seconds": 1.7,
//                            "work_seconds": 1.4}]},
//    "products": [{"file": "beauty.exr", "pixels": 2073600,
//                  "render": {"seconds": 72.0, "samples_per_pixel": 512,
//                             "devices": [...],
//                             "workers": [{"name": "render02",
//                                          "passes": 416, ...,
//                                          "devices": [{"name": "cpu0",
//                                                       "seconds": 70.2}]}]},
//                  "merge": {"seconds": 0.038},
//                  "denoise": {"seconds": 0.845},
//                  "write": {"seconds": 0.096, ...,
//                            "blocked_seconds": null, ...}}],
//    "checkpoints": {"seconds": 0.71, "written": 1, "bytes": 33182510}}
//
// A product's pixels are its render's, which its denoise, when it has one,
// denoises all of. The commit's count of devices, and a product's count of
// files written, always one, are left out: the run lists the devices, and
// docs/adr/0023-phases-are-timed-and-reported.md gives the commit's
// `devices` and the write's fields to other figures. A blocked time is null
// when the PSI of umbra's cgroup could not be read
// (include/umbra/core/io_wait.h).
//
// The run's workers are those of the frame's commit and renders, each
// once, in the order they first appear: a worker may join or leave between
// frames, so they are the frame's, and their devices' models are null,
// since a worker's join names its devices only; two workers of one host
// are one entry. A render without workers writes no `workers` member at
// all, so that its line is the same as before workers existed.
//
// The hints the frame fired (include/umbra/delegate/hints.h) come last,
// under `hints`, each with its rule, the worker it is about if any, the
// figures it read, its finding and its remedy:
//
//    "hints": [{"rule": "cpu-limit",
//               "figures": {"throttled_seconds": 12.0, "frame_seconds": 40.0,
//                           "cpu_limit": 4, "cpus": 32},
//               "finding": "the container's CPU limit, 4 CPUs, held umbra back
//               ...", "remedy": "Give the container the CPUs umbra runs
//               on:\n..."}]
//
// A healthy frame fires none and writes no `hints` member, so that its line
// is the same as before hints existed.

#include "stats_report.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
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
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/io_wait.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/hints.h"
#include "umbra/delegate/session.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/worker_figures.h"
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

// The time a phase was blocked on IO, in seconds; null without PSI.
Value BlockedOf(const core::IoFigures& figures) {
  return figures.blocked.has_value() ? Seconds(*figures.blocked) : Value();
}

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

// The array of `value_of` of each of `items`, in their order.
template <typename Item, typename ValueOf>
Value ArrayOf(const std::vector<Item>& items, const ValueOf& value_of) {
  Array array;
  array.reserve(items.size());
  for (const Item& item : items) {
    array.push_back(value_of(item));
  }
  return array;
}

// A device of the run: its name, and its model, null when unknown.
Value ReportDeviceOf(const ReportDevice& device) {
  return Object{
      {.name = "name", .value = device.name},
      {.name = "model", .value = TextOrNull(device.model)},
  };
}

// A worker of the run: its name, and its devices, their models unknown.
Value RunWorkerOf(const device::WorkerFigures& worker) {
  Array devices;
  devices.reserve(worker.devices.size());
  for (const std::string& name : worker.devices) {
    devices.push_back(ReportDeviceOf({.name = name, .model = {}}));
  }
  return Object{
      {.name = "name", .value = worker.name},
      {.name = "devices", .value = std::move(devices)},
  };
}

// The workers of `frame`'s commit and renders, each once, in the order
// they first appear.
std::vector<device::WorkerFigures> WorkersOf(
    const delegate::FrameStatistics& frame) {
  std::vector<device::WorkerFigures> workers;
  const auto add = [&workers](const device::WorkerFigures& worker) {
    if (!std::ranges::contains(workers, worker.name,
                               &device::WorkerFigures::name)) {
      workers.push_back(worker);
    }
  };
  std::ranges::for_each(frame.commit.workers, add);
  for (const delegate::ProductStatistics& product : frame.products) {
    std::ranges::for_each(product.render.workers, add);
  }
  return workers;
}

// Appends to `members` the member `workers`, the array of `value_of` of
// each of `items`, unless `items` is empty.
template <typename Item, typename ValueOf>
void AddWorkers(Object& members, const std::vector<Item>& items,
                const ValueOf& value_of) {
  if (!items.empty()) {
    members.push_back({.name = "workers", .value = ArrayOf(items, value_of)});
  }
}

// The run's identity, with the render settings prim of `settings_path`
// and the workers of `frame`.
Value RunOf(const RunIdentity& run, const std::string& settings_path,
            const delegate::FrameStatistics& frame) {
  Object members{
      {.name = "umbra", .value = run.umbra},
      {.name = "commit", .value = TextOrNull(run.commit)},
      {.name = "scene", .value = run.scene},
      {.name = "settings", .value = settings_path},
      {.name = "devices", .value = ArrayOf(run.devices, ReportDeviceOf)},
  };
  AddWorkers(members, WorkersOf(frame), RunWorkerOf);
  return members;
}

// The load of the stage: its time, its layers and the prims a render
// traverses, the layers' bytes on disk, and its IO.
Value LoadOf(const delegate::LoadStatistics& load) {
  return Object{
      {.name = "seconds", .value = Seconds(load.time)},
      {.name = "layers", .value = load.layers},
      {.name = "prims", .value = load.prims},
      {.name = "layer_bytes", .value = load.layer_bytes},
      {.name = "fileless_layers", .value = load.fileless_layers},
      {.name = "blocked_seconds", .value = BlockedOf(load.io)},
      {.name = "major_faults", .value = load.io.major_faults},
      {.name = "read_bytes", .value = load.io.read_bytes},
      {.name = "written_bytes", .value = load.io.written_bytes},
  };
}

// The syncs of one type of prim: their count and their summed work.
Value PrimSyncsOf(const delegate::PrimSyncStatistics& syncs) {
  return Object{
      {.name = "prims", .value = syncs.prims},
      {.name = "work_seconds", .value = Seconds(syncs.work)},
  };
}

// The syncs of each type of prim of `sync`, under its key in
// delegate::kPrimTypeNames.
Value PrimTypesOf(const delegate::SyncStatistics& sync) {
  Object types;
  types.reserve(delegate::kPrimTypes);
  for (std::size_t type = 0; type < delegate::kPrimTypes; ++type) {
    types.push_back({
        .name = std::string(delegate::kPrimTypeNames.at(type).key),
        .value = PrimSyncsOf(sync.prim_types.at(type)),
    });
  }
  return types;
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
  return Object{
      {.name = "name", .value = device.name},
      {.name = "seconds", .value = Seconds(figures.time())},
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

// A worker's part of the commit: its name, the bytes that crossed its
// connections and their time, and its own work.
Value WorkerCommitOf(const device::WorkerFigures& worker) {
  return Object{
      {.name = "name", .value = worker.name},
      {.name = "sent_bytes", .value = worker.sent_bytes},
      {.name = "received_bytes", .value = worker.received_bytes},
      {.name = "network_seconds", .value = Seconds(worker.network)},
      {.name = "work_seconds", .value = Seconds(worker.work)},
  };
}

// The commit: its time, and each device's, in the devices' order, then
// each worker's.
Value CommitOf(const delegate::CommitStatistics& commit) {
  Object members{
      {.name = "seconds", .value = Seconds(commit.time)},
      {.name = "devices", .value = ArrayOf(commit.by_device, DeviceCommitOf)},
  };
  AddWorkers(members, commit.workers, WorkerCommitOf);
  return members;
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

// A worker's part of a product's render: its name, the passes its film
// averages, the bytes that crossed its connections and their time, and its
// own work, then each of its devices' time rendering its batches.
Value WorkerRenderOf(const device::WorkerFigures& worker) {
  Array devices;
  devices.reserve(worker.rendering.size());
  for (std::size_t index = 0;
       index < std::min(worker.devices.size(), worker.rendering.size());
       ++index) {
    devices.emplace_back(Object{
        {.name = "name", .value = worker.devices.at(index)},
        {.name = "seconds", .value = Seconds(worker.rendering.at(index))},
    });
  }
  return Object{
      {.name = "name", .value = worker.name},
      {.name = "passes", .value = worker.passes},
      {.name = "sent_bytes", .value = worker.sent_bytes},
      {.name = "received_bytes", .value = worker.received_bytes},
      {.name = "network_seconds", .value = Seconds(worker.network)},
      {.name = "work_seconds", .value = Seconds(worker.work)},
      {.name = "devices", .value = std::move(devices)},
  };
}

// A product's render: its time, its samples per pixel, and each device's
// part, in the devices' order, then each worker's.
Value RenderOf(const delegate::RenderStatistics& render) {
  Object members{
      {.name = "seconds", .value = Seconds(render.time)},
      {.name = "samples_per_pixel", .value = render.samples_per_pixel},
      {.name = "devices", .value = ArrayOf(render.devices, DeviceRenderOf)},
  };
  AddWorkers(members, render.workers, WorkerRenderOf);
  return members;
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
// channels, how its pixels are compressed, and its IO.
Value WriteOf(const delegate::WriteStatistics& write) {
  return Object{
      {.name = "seconds", .value = Seconds(write.time)},
      {.name = "bytes", .value = write.bytes},
      {.name = "vars", .value = write.vars},
      {.name = "channels", .value = write.channels},
      {.name = "compression", .value = write.compression},
      {.name = "blocked_seconds", .value = BlockedOf(write.io)},
      {.name = "major_faults", .value = write.io.major_faults},
      {.name = "read_bytes", .value = write.io.read_bytes},
      {.name = "written_bytes", .value = write.io.written_bytes},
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

// The checkpoints written while the frame rendered.
Value CheckpointsOf(const delegate::CheckpointStatistics& checkpoints) {
  return Object{
      {.name = "seconds", .value = Seconds(checkpoints.time)},
      {.name = "written", .value = checkpoints.written},
      {.name = "bytes", .value = checkpoints.bytes},
  };
}

// A figure a hint read: an integer when it is one, as its bytes and counts
// are, else a number, as its seconds and shares are.
Value HintFigureOf(double value) {
  // Below 2^53 a double holds every integer exactly.
  constexpr double kLargestExact = 9007199254740992.0;
  if (value >= 0.0 && std::trunc(value) == value && value <= kLargestExact) {
    return static_cast<std::uint64_t>(value);
  }
  return value;
}

// A hint the frame fired: its rule, the worker it is about when it is
// about one, the figures it read, its finding and its remedy.
Value HintOf(const delegate::Hint& hint) {
  Object figures;
  figures.reserve(hint.figures.size());
  for (const delegate::HintFigure& figure : hint.figures) {
    figures.push_back(
        {.name = figure.name, .value = HintFigureOf(figure.value)});
  }
  Object members{{.name = "rule", .value = hint.rule}};
  if (!hint.worker.empty()) {
    members.push_back({.name = "worker", .value = hint.worker});
  }
  members.push_back({.name = "figures", .value = std::move(figures)});
  members.push_back({.name = "finding", .value = hint.finding});
  members.push_back({.name = "remedy", .value = hint.remedy});
  return members;
}

// The whole line of `frame`, in the order the README lists its fields;
// `hints` last, when the frame fired any.
Value LineOf(const RunIdentity& run, const std::string& settings_path,
             const delegate::Session& session) {
  const delegate::FrameStatistics& frame = session.statistics();
  Object members{
      {.name = "schema", .value = kSchema},
      {.name = "run", .value = RunOf(run, settings_path, frame)},
      {.name = "load", .value = LoadOf(session.load_statistics())},
      {.name = "frame", .value = FrameOf(frame.frame)},
      {.name = "seconds", .value = Seconds(frame.time)},
      {.name = "end_seconds", .value = Seconds(frame.end)},
      {.name = "peak_rss_bytes", .value = frame.peak_rss_bytes},
      {.name = "sync", .value = SyncOf(frame.sync)},
      {.name = "commit", .value = CommitOf(frame.commit)},
      {.name = "products", .value = ArrayOf(frame.products, ProductOf)},
      {.name = "checkpoints", .value = CheckpointsOf(frame.checkpoints)},
  };
  if (!session.hints().empty()) {
    members.push_back(
        {.name = "hints", .value = ArrayOf(session.hints(), HintOf)});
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
    const RunIdentity& run, const delegate::Session& session) {
  auto line =
      ext::json::Serialize(LineOf(run, session.settings().path, session));
  if (!line.has_value()) {
    return std::unexpected(Error(
        line.error().code(), std::format("cannot write the stats file '{}': {}",
                                         path_, line.error().message())));
  }
  line->push_back('\n');
  return WriteAll(file_, *line, path_);
}

}  // namespace umbra
