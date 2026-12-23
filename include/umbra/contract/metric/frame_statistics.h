// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The figures of a render: the time of each of its phases, the sizes that
// say how much work each phase was, and the host's peak RSS
// (docs/adr/0023-phases-are-timed-and-reported.md).
//
// The phases of a render (GLOSSARY.md) are loading the stage, once, then
// the sync and the commit of each frame. Each render product of the frame
// then has its render, its denoise and its write. Each phase is timed once,
// by the base::diagnostic::ProgressPhase that writes its line
// (include/umbra/base/diagnostic/progress.h). The phase's time and sizes are
// kept here as the phase ends:
// - the render delegate's session keeps the load, the sync and the commit;
// - the render delegate's render pass keeps each product's render;
// - the caller that writes the products keeps their write.
//
// No device touches anything here. A device's figures of a product are
// read once its render of the product has returned. Meanwhile the device
// may render the next product. On a distributed render, the coordinator node
// denoises and writes the products, and writes the checkpoints. It keeps
// their figures in its own report of the frame
// (include/umbra/coordinator/run/frame_report.h), with these structs. The
// summary line, the report and the hints all read these figures, so they
// cannot disagree.
//
// The structs, what each holds, and how often:
//
//   LoadStatistics       layers, prims, layer bytes,  once per render
//                        IO
//   FrameStatistics      the frame's total, peak RSS  once per frame
//     SyncStatistics     prims, triangles, host-copy bytes
//       PrimSyncStatistics   syncs, work              per PrimType
//       DicingStatistics     meshes, work, wall and CPU time, triangles
//       HostCopyStatistics   bytes                    by kind
//     CommitStatistics   devices
//       DeviceCommitStatistics  bytes held and copied,    once per device
//                               structures, TLAS
//     ProductStatistics                               once per product
//       RenderStatistics   samples per pixel, pixels
//         DeviceRenderStatistics  passes              once per device
//       WriteStatistics    files, bytes, vars, channels, compression, IO
//
//   DenoiseStatistics    pixels, device               the coordinator node's,
//                                                     per product it denoises
//   CheckpointStatistics written, bytes               the coordinator node's,
//                                                     per run
//   CheckpointWriteStatistics  bytes, IO              the coordinator node's,
//                                                     per checkpoint written
//
// The load, the writes and the checkpoints read and write files, so they
// also keep their IO:
// the time they spent blocked on it, and the IO umbra caused meanwhile
// (include/umbra/base/machine/io_wait.h).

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

// The time a phase took, in seconds, from the start to the end that its
// base::diagnostic::ProgressPhase measured.
using PhaseTime = std::chrono::duration<double>;

// Loading the stage: opening and composing its layers, once per render.
struct LoadStatistics {
  // The load's time: opening the stage, counting its prims included.
  PhaseTime time{};
  // The layers composed into the stage.
  LayerCount layers;
  // The prims a render traverses: active, loaded, defined, not abstract.
  PrimCount prims;
  // The on-disk sizes of the layers backed by a file, summed.
  base::quantity::Bytes layer_bytes{0};
  // The layers backed by no file (anonymous, in memory). They count 0 in
  // layer_bytes.
  LayerCount fileless_layers;
  // The IO over the load's time: blocked on the disk, or parsing. OpenUSD
  // memory-maps a .usdc layer, so the layer's reads are the major faults
  // here.
  base::machine::IoFigures io;
};

// The types of prim whose syncs are timed apart. Each type is an index
// into SyncStatistics::prim_types and kPrimTypeNames.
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
  // The syncs' times, summed. Hydra syncs prims in parallel, so this is
  // time of work summed across threads, not a span of the wall clock. It
  // may exceed the sync's own time.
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
  // The time from the first dicing's start to the last one's end. On a
  // machine of many cores, `work` about equal to `wall` means the dicings
  // ran one at a time.
  PhaseTime wall{};
  // The CPU time the process used over `wall`, on every thread. A dicing's
  // own time does not show how many threads refined it, but `cpu` does. It
  // is about `wall` when one core was busy, and n times `wall` when n were.
  // The syncs of other prims in that span count in it too.
  PhaseTime cpu{};
  // The triangles of the meshes' cages, before dicing. Each face of n
  // corners is fanned into n − 2 triangles.
  TriangleCount cage_triangles;
  // The triangles diced from the meshes' limit surfaces.
  TriangleCount triangles;
};

// The bytes the host copies hold as the commit starts
// (include/umbra/render/frontend/scene/host_copy.h), by kind: each array's
// elements, and the strings of the materials. A host copy holds only what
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
  // The device sits the frame out and renders none of it. A device that
  // ran out of memory sits out every frame after.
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
  // The commit's time: the change set's build, then the slowest device's
  // commit. Each device commits as it leaves the frame before. So the time
  // is not the span to the last device's end.
  PhaseTime time{};
  // The devices committed to.
  base::quantity::DeviceCount devices;
  // Each device's commit, in the order of the devices.
  std::vector<DeviceCommitStatistics> by_device;
  // The process's resident set size once every device has committed, while
  // the host copies are still held. So it holds the host copies and what
  // the CPU devices hold, read at the same moment as their figures. It is 0
  // when it cannot be read (RssBytes).
  base::quantity::Bytes rss_bytes{0};
};

// One device's part of a product's render: the passes it took from the
// counter that every device shares. The counter balances the load, since a
// faster device comes back for more
// (include/umbra/contract/pass/pass_counter.h).
struct DeviceRenderStatistics {
  // The device's name ("cpu0", "gpu0").
  std::string name;
  // The sample passes the device rendered. The devices' passes add up to
  // the product's samples per pixel. Each device's share of them is its
  // share of the work.
  base::quantity::PassCount passes;
  // The batches the device took the passes in, each about 100 ms long
  // (include/umbra/contract/pass/batch_size.h).
  base::quantity::BatchCount batches;
  // The mean time of a batch. Zero without any batch.
  PhaseTime batch_time{};
  // The device's time rendering, on the host thread that drives it: from
  // its first batch taken to its device film handed to the host. The
  // slowest device's time is about the render's.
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

// The render of a product: its sample passes, taken by every device from
// one counter (include/umbra/contract/pass/pass_counter.h).
struct RenderStatistics {
  // The render's time: from the first device's start to the slowest
  // device's end. The renders of a frame's products overlap. A device moves
  // on to the next product as it finds no pass left in its own
  // (include/umbra/device/pipeline/frame_render.h). So the products' times may
  // add up to more than the frame's render.
  PhaseTime time{};
  // The sample passes rendered, one sample of every pixel each.
  base::quantity::SampleCount samples_per_pixel;
  // The pixels of the product's data window.
  base::quantity::PixelCount pixels;
  // One per device of the render, in their order.
  std::vector<DeviceRenderStatistics> devices;
};

// The denoise of a product's color from its albedo and normal
// (include/umbra/coordinator/image/denoiser.h).
struct DenoiseStatistics {
  // The denoise's time: Open Image Denoise's filter, and the copies into
  // the other denoised vars.
  PhaseTime time{};
  // The pixels denoised: the whole data window.
  base::quantity::PixelCount pixels;
  // Where Open Image Denoise ran: the GPU's name ("gpu0"), or "cpu" for
  // every core of the host.
  std::string device;
};

// The write of a product's file.
struct WriteStatistics {
  // The write's time: the OpenEXR file encoded and written.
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
  // The IO over the write's time: blocked on the disk, or encoding.
  // written_bytes counts the file as OpenImageIO hands it to the page cache.
  base::machine::IoFigures io;
};

// The checkpoints written over a run, summed.
struct CheckpointStatistics {
  // The checkpoints' time, summed. Each checkpoint is copied from the
  // product films, written, flushed and renamed into place.
  PhaseTime time{};
  // How many were written.
  CheckpointCount written;
  // The bytes of the files written, as they lie on disk, summed.
  base::quantity::Bytes bytes{0};
};

// The write of one checkpoint: copied from the product films, written,
// flushed and renamed into place.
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
  // The product's file, written by the caller of the session once the
  // frame has rendered.
  WriteStatistics write;
};

// The figures of one frame, from the start of its sync to the end of its
// last write.
struct FrameStatistics {
  // The frame's time code; none for the default time.
  std::optional<base::quantity::TimeCode> time_code;
  // The frame's whole time, from the start of its sync to the end of its
  // last write: its phases and what runs between them.
  PhaseTime time{};
  // The prims that changed, into host copies.
  SyncStatistics sync;
  // The host copies, into every device's memory.
  CommitStatistics commit;
  // One per render product, in the render settings' order.
  std::vector<ProductStatistics> products;
  // The host's peak resident set size since umbra started. It is read once
  // as the frame ends, so it is never below an earlier frame's.
  base::quantity::Bytes peak_rss_bytes{0};
};

}  // namespace umbra::contract::metric

UMBRA_ASSUME_NONNULL_END
