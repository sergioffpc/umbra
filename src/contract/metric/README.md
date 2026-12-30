# metric

The `metric` module holds what a run measures of itself: how long each phase
of a frame took, and how much work it did. From those figures it also makes
the hints, the advice that a run ends with, and the JSON of the report
([ADR 0023](../../../docs/adr/0023-phases-are-timed-and-reported.md),
[ADR 0025](../../../docs/adr/0025-a-run-ends-with-measured-hints.md)).

The module stands between those who measure and those who report. The render
nodes measure the load, the sync, the commit and the render. The coordinator
node measures the writes and the checkpoints. Each keeps its
figures in the module's structs, and `protocol` carries a render node's figures
to the coordinator node. The summary line, the report and the hints all read
those figures, so they show the same numbers. The module itself times no phase.

The module depends on `core`, `quantity`, `identity`, `diagnostic` and
`machine`. The hints read the state of the system from `machine`. It depends on
`pass`, for the counts of the rays that a device traced. It also depends on
`bridge::json`, the JSON bridge, which writes the report's JSON.

Each header explains its idea in full. This page says where to find what.

Public headers (`include/umbra/contract/metric/`):

- `frame_statistics.h`: the figures of a render, with one struct per phase. It
  explains the phases of a frame, and says who fills each struct.
- `frame_counts.h`: the tags of what those figures count: layers, prims, diced
  meshes, triangles, written files and vars, and checkpoints. Each has its
  count, such as `PrimCount`.
- `commit_figures.h`: `CommitFigures`, what a device counts of its own commit.
  It holds the time of each part of the commit, the bytes copied, the BLASes
  kept, refitted and rebuilt, and the instances of the TLAS. It also holds the
  bytes that the device's memory holds, by `MemoryKind`. The figures are plain
  data, and cross the GPU module's ABI as they are. `HeldText` words what took
  a device's memory, with its largest kinds, for the warning and the error of
  a device that runs out of it; `commit_figures.cc` holds it.
- `byte_range.h`: `ByteRange`, the fewest and the most bytes that a size may
  be, and `RangeByKind`, one range per `MemoryKind`. This file owns what a
  range of bytes means. A device's memory estimate gives them
  (`include/umbra/device/pipeline/memory_estimate.h`).
- `device_kind.h`: `DeviceKind`, the two kinds of device, and the name of each
  device: `cpu<node>` or `gpu<ordinal>`. This file owns why a run renders on one
  kind alone. The header is apart from the `Device`
  interface of `include/umbra/device/pipeline/device.h`, so that the protocol
  and the coordinator node can include it alone. A coordinator node has no
  devices ([ADR 0035](../../../docs/adr/0035-only-the-render-node-renders.md)).
- `peak_rss.h`: the memory of umbra's process in RAM, now and at its peak. It
  explains what the RSS is.
- `hints.h`: what a hint is, and the rules that give one, each with its
  threshold and who applies it.
- `report_json.h`: the JSON of each struct of the frame statistics, and of a
  hint, for the report of a frame, `stats.<frame>.json`.
  `apps/umbra/diagnostics.md` documents the report's fields.

In `src/contract/metric/`, `hints.cc` says how each rule decides and words its
hint. `device_hints.cc` does so for the rules about devices. `hint_figures.h` holds what the rules share.

The tests are in `tests/contract/metric/`.
