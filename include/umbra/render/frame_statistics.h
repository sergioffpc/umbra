// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The figures of a render: the time of each of its phases and the sizes
// that say how much work each was, and the host's peak RSS
// (docs/adr/0023-phases-are-timed-and-reported.md).
//
// The phases of a render (GLOSSARY.md) are loading the stage, once, then for
// each frame the sync, the commit, and for each render product its render,
// the merge of the devices' films, its denoise and its write. Each phase is
// timed once, by the core::ProgressPhase that writes its line
// (include/umbra/core/progress.h), and its time and sizes are kept here as
// the phase ends: the render delegate's session keeps the load, the sync and
// the commit, its render pass each product's render, merge and denoise, and
// the caller that writes the products their write. No device touches anything
// here: a device's figures of a product are read once its render of the product
// has returned, while it may render the next. The
// frame's summary line, the render's, and any report all read these
// figures, so they cannot disagree.
//
//   LoadStatistics       layers, prims, layer bytes,  once per render
//                        IO
//   FrameStatistics      the frame's total and end,   once per frame
//                        peak RSS
//     SyncStatistics     prims, triangles, host-copy bytes
//       PrimSyncStatistics   syncs, work              per PrimType
//       DicingStatistics     meshes, work, wall and CPU time, triangles
//       HostCopyStatistics   bytes                    by kind
//     CommitStatistics   devices
//       DeviceCommitStatistics  bytes held and copied,    once per device
//                               structures, top level
//       device::WorkerFigures   network bytes and time,   once per remote
//                               work time                 worker
//     ProductStatistics                               once per product
//       RenderStatistics   samples per pixel, pixels
//         DeviceRenderStatistics  passes              once per device
//         device::WorkerFigures   passes, network bytes   once per remote
//                                 and time, work time     worker
//       MergeStatistics    films, bytes
//       DenoiseStatistics  pixels, device             if it denoises
//       WriteStatistics    files, bytes, vars, channels, compression, IO
//     CheckpointStatistics  written, bytes            while it rendered
//
// The checkpoints of a run (include/umbra/delegate/checkpoint.h) are written
// by a thread of their own while the frame renders, so the caller that
// writes the products keeps theirs in the frame's statistics too, as it
// ends the frame.
//
// The load and the writes read and write files, so they also keep their IO:
// the time they spent blocked on it, and the IO umbra caused meanwhile
// (include/umbra/core/io_wait.h).

#ifndef UMBRA_RENDER_FRAME_STATISTICS_H_
#define UMBRA_RENDER_FRAME_STATISTICS_H_

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/io_wait.h"
#include "umbra/core/safety.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/worker_figures.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// The time a phase took, in seconds, from the start to the end its
// core::ProgressPhase measured.
using PhaseTime = std::chrono::duration<double>;

// Loading the stage: opening and composing its layers, once per render.
struct LoadStatistics {
  // Its time: opening the stage, counting its prims included.
  PhaseTime time{};
  // The layers composed into the stage.
  std::uint64_t layers = 0;
  // The prims a render traverses: active, loaded, defined, not abstract.
  std::uint64_t prims = 0;
  // The on-disk sizes of the layers backed by a file, summed.
  std::uint64_t layer_bytes = 0;
  // The layers backed by no file (anonymous, in memory), which count 0 in
  // layer_bytes.
  std::uint64_t fileless_layers = 0;
  // Over the same time: blocked on the disk, or parsing. OpenUSD
  // memory-maps a .usdc layer, so its reads are the major faults here.
  core::IoFigures io;
};

// The types of prim whose syncs are timed apart, each an index into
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
  // It does: the types every scene renders with.
  kNamed,
  // It leaves the type out.
  kOmitted,
};

// How the debug lines and the report name a type of prim.
struct PrimTypeName {
  // Its key in the report's `sync.prim_types` ("meshes", "settings").
  std::string_view key;
  // One prim of it, in a line ("mesh", "render settings").
  std::string_view singular;
  // Several, in a line ("meshes", "render settings").
  std::string_view plural;
  // Whether the line of the syncs' counts names it at zero.
  ZeroSyncs zero;
};

// The name of each PrimType, by its value, in the order the lines and the
// report list them: adding a type adds its name here, and every line and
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
  // The syncs, one per prim that synced: every prim of the type on the first
  // frame, those that changed on a later one.
  std::uint64_t prims = 0;
  // Their times summed. Hydra syncs prims in parallel, so this is time of
  // work, summed across threads, not a span of the wall clock: it may
  // exceed the sync's own time.
  PhaseTime work{};
};

// The limit surfaces diced in a frame (src/delegate/dicing.h): those of the
// meshes that synced, and of those refined again for a new dicing view.
struct DicingStatistics {
  // The meshes diced.
  std::uint64_t meshes = 0;
  // Their dicings' times summed across threads, as PrimSyncStatistics's.
  PhaseTime work{};
  // From the first dicing's start to the last one's end. Work about equal
  // to it on a machine of many cores means the dicings ran one at a time.
  PhaseTime wall{};
  // The CPU time the process used over `wall`, on every thread. A dicing's
  // own time does not show how many threads refined it; this does: about
  // `wall` when one core was busy, n times it when n were. The syncs of
  // other prims in that span count in it too.
  PhaseTime cpu{};
  // The triangles of their cages, each face fanned into n − 2: the
  // triangles before dicing.
  std::uint64_t cage_triangles = 0;
  // The triangles diced from their limit surfaces.
  std::uint64_t triangles = 0;
};

// The bytes the host copies hold as the commit starts
// (src/delegate/host_copy.h), by kind: each array's elements, and the
// strings of the materials. A host copy holds only what changed, and is freed
// once committed, so these are the bytes of the frame's changes.
struct HostCopyStatistics {
  // The meshes' points, every motion sample.
  std::uint64_t points = 0;
  // The meshes' triangles, source faces, polygon sizes, material indices,
  // and the corner indices of their primvars.
  std::uint64_t indices = 0;
  // The values of the meshes' primvars, their normals included, and of
  // their instances' primvars.
  std::uint64_t primvars = 0;
  // The transforms of the meshes' and the lights' instances, every motion
  // sample.
  std::uint64_t instances = 0;
  // The material networks: their nodes, parameters, connections and
  // strings.
  std::uint64_t materials = 0;
  // The lights but their instances: their shapes, IES profiles, tilt
  // factors and portals.
  std::uint64_t lights = 0;
  // The cameras, with their transforms.
  std::uint64_t cameras = 0;
};

// The sync of a frame: Hydra's prims converting what changed into host
// copies (src/delegate/hydra.h).
struct SyncStatistics {
  // Its time: every prim's sync, until the commit starts.
  PhaseTime time{};
  // The prims counted: every prim on the first frame, those that synced
  // again on a later one.
  std::uint64_t prims = 0;
  // The triangles of the meshes' host copies, those of a subdivided mesh
  // after dicing.
  std::uint64_t triangles = 0;
  // The bytes the host copies hold: the sum of host_copies.
  std::uint64_t host_copy_bytes = 0;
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

// The commit of one device, as the device counted it: what each figure
// means is in include/umbra/device/commit_figures.h.
// Whether a frame's render data fit a device's memory.
enum class CommitFit : std::uint8_t {
  // It fit: the device renders the frame.
  kFits,
  // It did not: the device sits the frame out, rendering none of it.
  kSatOut,
};

struct DeviceCommitStatistics {
  // The device's name ("cpu0", "gpu0").
  std::string name;
  // What its commit did, read once its commit returned.
  device::CommitFigures figures;
  // See CommitFit.
  CommitFit fit = CommitFit::kFits;
};

// The commit of a frame: the change set copied into every device's memory,
// and their acceleration structures updated (src/delegate/commit.h).
struct CommitStatistics {
  // Its time: the change set's build, then the slowest device's commit;
  // the devices commit as each leaves the frame before, so not the span to
  // the last device's end.
  PhaseTime time{};
  // The devices committed to.
  std::uint64_t devices = 0;
  // Each device's commit, in the order of the devices.
  std::vector<DeviceCommitStatistics> by_device;
  // Each remote worker's part of it, in the order of their session ids;
  // none in a render without workers.
  std::vector<device::WorkerFigures> workers;
};

// One device's part of a product's render: the passes it took from the
// counter every device shares, which balances the load by having a faster
// device come back for more (include/umbra/device/pass_counter.h).
struct DeviceRenderStatistics {
  // The device's name ("cpu0", "gpu0").
  std::string name;
  // The sample passes it rendered: the devices' passes add up to the
  // product's samples per pixel, and each one's share of them is its share
  // of the work.
  std::uint64_t passes = 0;
  // Its time rendering, on the host thread that drives it: from its first
  // batch taken to its film handed to the host, the slowest device's being
  // about the render's.
  PhaseTime time{};
  // Of that time, how long it waited for passes it did not have yet: on a
  // render node, for a block from the coordinator, or for the product's
  // end (include/umbra/remote/render_node.h); none on a local render,
  // whose counter never keeps a device waiting.
  PhaseTime waiting{};
};

// The render of a product: its sample passes, taken by every device from
// one counter (include/umbra/device/pass_counter.h).
struct RenderStatistics {
  // Its time: from the first device's start to the slowest device's end.
  // The renders of a frame's products overlap, a device moving on to the
  // next product as it finds no pass left in its own
  // (src/delegate/frame_render.h), so their times may add up to more than
  // the frame rendered.
  PhaseTime time{};
  // The sample passes rendered, one sample of every pixel each.
  std::uint64_t samples_per_pixel = 0;
  // The pixels of the product's data window.
  std::uint64_t pixels = 0;
  // One per device of the render, in their order.
  std::vector<DeviceRenderStatistics> devices;
  // One per remote worker whose film was merged, in the order of their
  // session ids; none in a render without workers.
  std::vector<device::WorkerFigures> workers;
};

// The merge of a product's films, one per device, into its render buffers,
// each weighted by its count of passes. No line shows it; the frame's total
// includes it.
struct MergeStatistics {
  // Its time: every film merged, and the display updated once more.
  PhaseTime time{};
  // The films merged: those of the devices that rendered a pass.
  std::uint64_t films = 0;
  // The bytes those films hold in host memory, every plane of each: what
  // the merge reads.
  std::uint64_t bytes = 0;
};

// The denoise of a product's color from its albedo and normal
// (include/umbra/render/denoiser.h).
struct DenoiseStatistics {
  // Its time: Open Image Denoise's filter, and the copies into the
  // other denoised vars.
  PhaseTime time{};
  // The pixels denoised: the whole data window.
  std::uint64_t pixels = 0;
  // Where Open Image Denoise ran: the GPU's name ("gpu0"), or "cpu" for
  // every core of the host.
  std::string device;
};

// The write of a product's file.
struct WriteStatistics {
  // Its time: the OpenEXR file encoded and written.
  PhaseTime time{};
  // The files written.
  std::uint64_t files = 0;
  // The bytes of the files written, as they lie on disk: compressed.
  std::uint64_t bytes = 0;
  // The product's vars, each a layer of the file.
  std::uint64_t vars = 0;
  // The channels of every layer.
  std::uint64_t channels = 0;
  // How the file's pixels are compressed, as OpenImageIO names it ("zip").
  std::string compression;
  // Over the same time: blocked on the disk, or encoding. written_bytes
  // counts the file as OpenImageIO hands it to the page cache.
  core::IoFigures io;
};

// The checkpoints written while a frame rendered, from the end of the frame
// before to the end of this one, summed.
struct CheckpointStatistics {
  // Their time: each merged from the devices' films and written, flushed
  // and renamed into place, summed.
  PhaseTime time{};
  // How many were written.
  std::uint64_t written = 0;
  // The bytes of the files written, as they lie on disk, summed.
  std::uint64_t bytes = 0;
};

// The phases of one render product of a frame.
struct ProductStatistics {
  // The product's file, as its lines name it ("beauty.exr").
  std::string file;
  // Its sample passes on every device.
  RenderStatistics render;
  // Its devices' films merged into its render buffers.
  MergeStatistics merge;
  // None for a product with no denoised var, which is not denoised.
  std::optional<DenoiseStatistics> denoise;
  // Its file, written by the caller of the session once the frame has
  // rendered.
  WriteStatistics write;
};

// The figures of one frame, from the start of its sync to the end of its
// last write.
struct FrameStatistics {
  // The frame's time code; none for the default time.
  std::optional<double> frame;
  // The frame's whole time, from the start of its sync to the end of its
  // last write: its phases and what runs between them, the merges included.
  PhaseTime time{};
  // When it ended, the end of its last write, from the start of loading the
  // stage: two frames' ends give the wall time between them, which their
  // times add up to only when no two frames overlap.
  PhaseTime end{};
  // The prims that changed, into host copies.
  SyncStatistics sync;
  // The host copies, into every device's memory.
  CommitStatistics commit;
  // One per render product, in the render settings' order.
  std::vector<ProductStatistics> products;
  // The checkpoints written while it rendered.
  CheckpointStatistics checkpoints;
  // The host's peak resident set size since umbra started, read once as
  // the frame ends, so never below an earlier frame's.
  std::uint64_t peak_rss_bytes = 0;
};

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RENDER_FRAME_STATISTICS_H_
