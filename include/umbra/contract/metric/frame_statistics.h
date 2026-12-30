// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The figures of a render: how long each of its phases took, and how much work
// each phase did. This file owns what the figures of a phase are.
//
// The problem. A frame took a minute, and its user wants it faster. The minute
// alone does not say what to change. The time may have gone to reading the
// scene, to copying it to the GPUs, or to rendering. A time per phase is not
// enough either. A commit of 3 s is slow if it copied 10 MiB, and fast if it
// copied 30 GiB. So each phase needs its time, and sizes that say how much work
// it was (docs/adr/0023-phases-are-timed-and-reported.md).
//
// The phases. A phase is one part of umbra's work that umbra times
// (include/umbra/base/diagnostic/progress.h). Two kinds of process share a
// frame. The render nodes render it. The coordinator node hands out the work,
// and makes the image files from the films, the images that come back:
//
//   render node       load ─ sync ─ commit ─ render ──┐ films
//   coordinator node                                  └─▶ write
//
// - The load opens the scene's files. Each render node loads once per run.
// - The sync converts what changed in the scene
//   (include/umbra/render/frontend/delegate/hydra.h).
// - The commit gives that change to each device, each CPU or GPU that renders
//   (include/umbra/render/frontend/commit/commit.h).
// - The render and the write each run once per render product, an image file
//   that the frame makes.
//
// The phases overlap: a render node syncs a frame while its devices render the
// frame before. So the times of the phases need not add up to the frame's.
//
// The solution. Each phase has one struct here. Whoever runs the phase times it
// once, and fills the struct as the phase ends. Everyone else reads it: the
// lines that umbra logs, the hints (include/umbra/contract/metric/hints.h) and
// the report (include/umbra/contract/metric/report_json.h). If each of them
// measured for itself, they would show different times for one phase.
//
// Who fills what. A render node fills the load, the sync, the commit and the
// render, and sends them to the coordinator node
// (include/umbra/network/protocol/render_node_figures.h). The coordinator node
// fills the writes and the checkpoints
// (include/umbra/coordinator/run/frame_report.h). So no process fills all the
// members of a FrameStatistics. No device touches these structs. The host reads
// a device's figures once its commit, or its render of the product, is over.
//
//   LoadStatistics                 once per render node
//   FrameStatistics                once per frame
//     SyncStatistics
//       PrimSyncStatistics         once per PrimType
//       DicingStatistics
//       HostCopyStatistics
//     CommitStatistics
//       DeviceCommitStatistics     once per device
//     ProductStatistics            once per render product
//       RenderStatistics
//         DeviceRenderStatistics   once per device
//       WriteStatistics
//   CheckpointWriteStatistics      once per checkpoint
//   CheckpointStatistics           once per run
//
// The load, the writes and the checkpoints use files, so they also keep how
// long they waited for them (include/umbra/base/machine/io_wait.h).

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/pass/ray_counts.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

// The time a phase took, in seconds.
using PhaseTime = std::chrono::duration<double>;

// Loading the stage: opening the scene's files, its layers, and composing them
// into one scene (include/umbra/base/bridge/usd/stage.h). A render node loads
// once per run.
struct LoadStatistics {
  // The load's time: opening the stage, counting its prims included.
  PhaseTime time{};
  // The layers composed into the stage.
  LayerCount layers;
  // The prims, the objects of the scene, that a render traverses: active,
  // loaded, defined, not abstract.
  PrimCount prims;
  // The on-disk sizes of the layers backed by a file, summed.
  base::quantity::Bytes layer_bytes{0};
  // The layers with no file of their own: in memory, or inside a package. They
  // count 0 in layer_bytes.
  LayerCount fileless_layers;
  // The IO over the load's time. It tells a load that waited for the disk from
  // one that was busy parsing. OpenUSD maps a .usdc layer into memory, so the
  // layer's reads are the major faults here.
  base::machine::IoFigures io;
};

// The types of prim whose syncs are timed apart
// (include/umbra/render/frontend/delegate/hydra.h). Each type is an index into
// SyncStatistics::prim_types and kPrimTypeNames.
enum class PrimType : std::uint8_t {
  // A Mesh rprim, its dicing included.
  kMesh,
  // A Material sprim, its network translated.
  kMaterial,
  // One of UsdLux's lights.
  kLight,
  // A Camera sprim.
  kCamera,
  // A point instancer, or USD's native instancing, as Hydra gives it.
  kInstancer,
  // A RenderSettings prim.
  kSettings,
  // An rprim of a type umbra does not take, only counted.
  kUnsupported,
};

// The number of PrimTypes.
inline constexpr std::size_t kPrimTypes = 7;

// Whether a line of the sync names a type of prim none of which synced.
enum class ZeroSyncs : std::uint8_t {
  // The line names the type at zero: the types every scene renders with.
  kNamed,
  // The line leaves the type out at zero.
  kOmitted,
};

// How the debug lines and the report name a type of prim.
struct PrimTypeName {
  // The type's key in the report's `sync.prim_types` ("meshes",
  // "settings").
  std::string_view key;
  // One prim of the type, in a line ("mesh", "render settings").
  std::string_view singular;
  // Several prims of the type, in a line ("meshes", "render settings").
  std::string_view plural;
  // Whether the line of the syncs' counts names the type at zero.
  ZeroSyncs zero;
};

// The name of each PrimType, by its value, in the order that the lines and
// the report list them. A new type adds its name here, and every line and
// the report follow.
inline constexpr std::array<PrimTypeName, kPrimTypes> kPrimTypeNames = {
    PrimTypeName{
        .key = "meshes",
        .singular = "mesh",
        .plural = "meshes",
        .zero = ZeroSyncs::kNamed,
    },
    PrimTypeName{
        .key = "materials",
        .singular = "material",
        .plural = "materials",
        .zero = ZeroSyncs::kNamed,
    },
    PrimTypeName{
        .key = "lights",
        .singular = "light",
        .plural = "lights",
        .zero = ZeroSyncs::kNamed,
    },
    PrimTypeName{
        .key = "cameras",
        .singular = "camera",
        .plural = "cameras",
        .zero = ZeroSyncs::kNamed,
    },
    PrimTypeName{
        .key = "instancers",
        .singular = "instancer",
        .plural = "instancers",
        .zero = ZeroSyncs::kOmitted,
    },
    PrimTypeName{
        .key = "settings",
        .singular = "render settings",
        .plural = "render settings",
        .zero = ZeroSyncs::kOmitted,
    },
    PrimTypeName{
        .key = "unsupported",
        .singular = "unsupported rprim",
        .plural = "unsupported rprims",
        .zero = ZeroSyncs::kOmitted,
    },
};

// The syncs of the prims of one type in a frame, and their work.
struct PrimSyncStatistics {
  // The syncs, one per prim that synced. On the first frame every prim of
  // the type syncs. On a later frame, those that changed sync.
  PrimCount prims;
  // The syncs' times, summed. Many prims sync at once, so the sum may exceed
  // the sync's own time (include/umbra/render/frontend/delegate/sync_counter.h
  // explains work and wall time).
  PhaseTime work{};
};

// The limit surfaces diced in a frame
// (include/umbra/render/frontend/subdivision/dicing.h): those of the meshes
// that synced, and of those refined again for a new dicing view.
struct DicingStatistics {
  // The meshes diced.
  DicedMeshCount meshes;
  // The dicings' times, summed across threads, as PrimSyncStatistics::work
  // is.
  PhaseTime work{};
  // The time from the first dicing's start to the last one's end. When `work`
  // is about equal to `wall`, the dicings ran one at a time.
  PhaseTime wall{};
  // The CPU time the process used over `wall`, on every thread. A dicing's
  // own time does not show how many threads refined it, but `cpu` does. It
  // is about `wall` when one core was busy, and n times `wall` when n were.
  // The syncs of other prims in that span count in it too.
  PhaseTime cpu{};
  // The triangles of the meshes' cages, the points and faces that the scene
  // gives, before dicing. Each face of n corners counts as n − 2 triangles.
  TriangleCount cage_triangles;
  // The triangles diced from the meshes' limit surfaces.
  TriangleCount triangles;
};

// The bytes the host copies hold as the commit starts, by kind. A host copy is
// a prim in umbra's own form, on its way to the devices
// (include/umbra/render/frontend/scene/host_copy.h). It holds only what
// changed, and is freed once committed. So these are the bytes of the frame's
// changes.
struct HostCopyStatistics {
  // The meshes' points, every motion sample.
  base::quantity::Bytes points{0};
  // The meshes' triangles, source faces, polygon sizes, material indices,
  // and the corner indices of their primvars.
  base::quantity::Bytes indices{0};
  // The values of the meshes' primvars, their normals included, and of
  // their instances' primvars.
  base::quantity::Bytes primvars{0};
  // The transforms of the meshes' and the lights' instances, every motion
  // sample.
  base::quantity::Bytes instances{0};
  // The material networks: their nodes, parameters, connections and
  // strings.
  base::quantity::Bytes materials{0};
  // The lights, without their instances: their shapes, IES profiles, tilt
  // factors and portals.
  base::quantity::Bytes lights{0};
  // The cameras, with their transforms.
  base::quantity::Bytes cameras{0};
};

// The bytes of `copies` under the MemoryKind of the same name. The kinds that
// no host copy holds, such as the textures, are 0.
[[nodiscard]] inline HeldByKind KindsOf(const HostCopyStatistics& copies) {
  HeldByKind kinds;
  kinds.at(MemoryKind::kPoints) = copies.points;
  kinds.at(MemoryKind::kIndices) = copies.indices;
  kinds.at(MemoryKind::kPrimvars) = copies.primvars;
  kinds.at(MemoryKind::kInstances) = copies.instances;
  kinds.at(MemoryKind::kMaterials) = copies.materials;
  kinds.at(MemoryKind::kLights) = copies.lights;
  kinds.at(MemoryKind::kCameras) = copies.cameras;
  return kinds;
}

// The sync of a frame: Hydra's prims converting what changed into host
// copies (include/umbra/render/frontend/delegate/hydra.h).
struct SyncStatistics {
  // The sync's time: every prim's sync, until the commit starts.
  PhaseTime time{};
  // The prims counted: every prim on the first frame, those that synced
  // again on a later one.
  PrimCount prims;
  // The triangles of the meshes' host copies, those of a subdivided mesh
  // after dicing.
  TriangleCount triangles;
  // The bytes the host copies hold: the sum of host_copies.
  base::quantity::Bytes host_copy_bytes{0};
  // host_copy_bytes by kind.
  HostCopyStatistics host_copies;
  // The syncs and work of each type of prim, by its PrimType's value.
  std::array<PrimSyncStatistics, kPrimTypes> prim_types{};
  // The meshes diced, in the sync or for a new dicing view.
  DicingStatistics dicing;

  // The syncs of the prims of `type`; cheap.
  [[nodiscard]] const PrimSyncStatistics& syncs(PrimType type) const
      UMBRA_LIFETIMEBOUND {
    return prim_types.at(static_cast<std::size_t>(type));
  }
};

// Whether a frame's render data fit a device's memory.
enum class CommitFit : std::uint8_t {
  // The render data fit: the device renders the frame.
  kFits,
  // The render data did not fit, at this frame's commit or an earlier one.
  // The device renders none of this frame, nor of any after it.
  kSatOut,
};

// The commit of one device, as the device counted it. What each figure
// means is in include/umbra/contract/metric/commit_figures.h.
struct DeviceCommitStatistics {
  // The device's name ("cpu0", "gpu0").
  std::string name;
  // What the device's commit did, read once the commit returned.
  CommitFigures figures;
  // See CommitFit.
  CommitFit fit = CommitFit::kFits;
};

// The commit of a frame: the change set copied into every device's memory,
// and their acceleration structures updated
// (include/umbra/render/frontend/commit/commit.h).
struct CommitStatistics {
  // The commit's time: building the change set, then the slowest device's
  // commit. Each device commits as it leaves the frame before, so a device
  // may start late. The wait before its start does not count.
  PhaseTime time{};
  // The devices committed to.
  base::quantity::DeviceCount devices;
  // Each device's commit, in the order of the devices.
  std::vector<DeviceCommitStatistics> by_device;
  // The process's RSS once every device has committed, while the host copies
  // are still held (include/umbra/contract/metric/peak_rss.h). So it includes
  // the host copies and what the CPU devices hold. 0 when it cannot be read.
  base::quantity::Bytes rss_bytes{0};
};

// One device's part of a product's render: the sample passes it took from the
// counter that the devices share. A pass is one sample of every pixel
// (include/umbra/contract/pass/image_tile_counter.h).
struct DeviceRenderStatistics {
  // The device's name ("cpu0", "gpu0").
  std::string name;
  // The passes the device rendered. Its share of the product's passes is its
  // share of the work.
  base::quantity::PassCount passes;
  // The batches of the device's log, one per render of a product
  // (include/umbra/contract/pass/batch_log.h).
  base::quantity::BatchCount batches;
  // The mean time of a batch. Zero without any batch.
  PhaseTime batch_time{};
  // The time that the host thread of the device spent in the render of the
  // product, its waits included. A device that goes back to the product adds
  // to it.
  PhaseTime time{};
  // The part of `time` the device waited for passes it did not have yet. On
  // a render node, it waits for a block from the coordinator node, or for the
  // product's end (include/umbra/network/service/render_node.h).
  PhaseTime waiting{};
  // The samples the device dropped as not finite: one pass of one pixel
  // each (include/umbra/render/backend/integrator/pixel_sums.h). A sample
  // dropped is a fault in a shader or the scene, so any is worth a warning.
  base::quantity::SampleTotal dropped_samples;
  // The rays the device traced, by kind
  // (include/umbra/contract/pass/ray_counts.h).
  contract::pass::RayCounts rays;
};

// The render of a product on the devices of one render node.
struct RenderStatistics {
  // The render's time: from the first device's start to the last device's
  // end. A device that finds no pass left moves on to the next product, while
  // others still render this one
  // (include/umbra/device/pipeline/frame_render.h). So the products' times may
  // add up to more than the frame's render.
  PhaseTime time{};
  // The samples per pixel that the whole product takes. Several render nodes
  // may share them, so the devices here may have rendered only a part.
  base::quantity::SampleCount samples_per_pixel;
  // The pixels of the product's data window.
  base::quantity::PixelCount pixels;
  // One per device of the render, in their order.
  std::vector<DeviceRenderStatistics> devices;
};

// The write of a product's file.
struct WriteStatistics {
  // The write's time: the OpenEXR file encoded, written and flushed to the
  // disk.
  PhaseTime time{};
  // The files written.
  WrittenFileCount files;
  // The bytes of the files written, as they lie on disk: compressed.
  base::quantity::Bytes bytes{0};
  // The product's vars, each a layer of the file.
  WrittenVarCount vars;
  // The channels of every layer.
  base::quantity::ChannelCount channels;
  // How the file's pixels are compressed, as OpenImageIO names it ("zip").
  std::string compression;
  // The IO over the write's time. It tells a write that waited for the disk
  // from one that was busy compressing. written_bytes counts the file as
  // OpenImageIO hands it to the page cache.
  base::machine::IoFigures io;
};

// The checkpoints written over a run, summed. A checkpoint is the file from
// which a stopped run goes on
// (include/umbra/coordinator/checkpoint/checkpoint_file.h).
struct CheckpointStatistics {
  // The checkpoints' write times, summed.
  PhaseTime time{};
  // How many were written.
  CheckpointCount written;
  // The bytes of the files written, as they lie on disk, summed.
  base::quantity::Bytes bytes{0};
};

// The write of one checkpoint: written, flushed and renamed into place.
struct CheckpointWriteStatistics {
  // The write's time.
  PhaseTime time{};
  // The bytes of the file written, as it lies on disk.
  base::quantity::Bytes bytes{0};
  // The IO over the write's time, as for a product's write.
  base::machine::IoFigures io;
};

// The phases of one render product of a frame.
struct ProductStatistics {
  // The product's file, as its lines name it ("beauty.exr").
  std::string file;
  // The product's sample passes on every device.
  RenderStatistics render;
  // The product's file, which the coordinator node writes once the product is
  // rendered.
  WriteStatistics write;
};

// The figures of one frame, as one process sees it: a render node, or the
// coordinator node. The file's description says who fills what.
struct FrameStatistics {
  // The frame's time code; none for the default time.
  std::optional<base::quantity::TimeCode> time_code;
  // The frame's whole time: its phases, and what runs between them. On a render
  // node, it runs from the start of the sync to the frame's end. On the
  // coordinator node, it runs from the frame's announcement to the render nodes
  // to the end of the last write.
  PhaseTime time{};
  // The prims that changed, into host copies.
  SyncStatistics sync;
  // The host copies, into every device's memory.
  CommitStatistics commit;
  // One per render product, in the render settings' order.
  std::vector<ProductStatistics> products;
  // The process's peak RSS since it started, read once the frame is over. It is
  // never below an earlier frame's (include/umbra/contract/metric/peak_rss.h).
  base::quantity::Bytes peak_rss_bytes{0};
};

}  // namespace umbra::contract::metric

UMBRA_ASSUME_NONNULL_END
