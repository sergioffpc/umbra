# metric

The `metric` module holds what a run measures of itself. That is the
figures of a frame, the hints those figures fire, and the JSON of the report
(`docs/adr/0023-phases-are-timed-and-reported.md`,
`docs/adr/0025-a-run-ends-with-measured-hints.md`). The module times no
phase itself. Each phase's owner keeps its figures in the module's structs.

A render node and the coordinator node agree on the figures. `protocol`
carries a render node's figures to the coordinator node, and the report
writes them as they are. The summary line, the report and the hints all
read the same structs, so they cannot disagree.

The module depends on `core`, `quantity`, `identity`, `diagnostic` and
`machine`. Its sizes are `Bytes` and its shares `Fraction`s, of `quantity`.
A render node's host is a `HostName`, of `identity`. The hints read the
state of the system from `machine`. The module also depends on
`bridge::json`, the JSON bridge, which writes the report's JSON.

Public headers (`include/umbra/contract/metric/`):

- `frame_statistics.h`: the figures of a render. They hold each phase's
  time and sizes, per frame and per render product, and the host's peak
  RSS. The commit holds the host's RSS as the last device committed. The
  render frontend keeps a render node's figures as each phase ends. The
  coordinator node keeps its own figures of the denoise, the writes and the
  checkpoints.
- `frame_counts.h`: the tags of what those figures count: layers, prims,
  diced meshes, triangles, written files and vars, and checkpoints. Each
  names its count, such as `PrimCount`.
- `commit_figures.h`: `CommitFigures`, what a device counts of its own
  commit. It counts the bytes its allocations hold after the commit, by
  `MemoryKind`, and the bytes it copied. It counts the BLASes it kept,
  refitted and rebuilt, and its TLAS's instances, as a `StructureCount`
  and a `TlasInstanceCount`. It times each part. The figures are plain data,
  and cross the GPU module's ABI as they are.
- `device_kind.h`: `DeviceKind`, the two kinds of device, a NUMA node's
  cores and a GPU. `DeviceKindName` names a kind, `cpu` or `gpu`, as the
  reports write it. `DeviceName` names every device: `cpu<node>` and
  `gpu<ordinal>`.

  The header is apart from the `Device` interface of
  `include/umbra/device/pipeline/device.h`. The protocol and the
  coordinator node include the kinds without the interface. A coordinator
  node has no devices (`docs/adr/0035-only-the-render-node-renders.md`).
- `peak_rss.h`: the host's peak RSS, which each frame's figures keep, and
  its RSS now, read once a frame's devices have committed.
- `hints.h`: the hints that a frame's figures fire. A hint fires when the
  figures show that the render waited on something outside umbra. The
  header gives each rule, its thresholds, the state of the system it
  reports, and the remedy it gives.
- `report_json.h`: the JSON of each struct of the frame statistics, and of
  a hint. The report of a render, `stats.<frame>.json`, writes it through
  the JSON bridge. `apps/umbra/diagnostics.md` documents the report's
  schema.

The tests are in `tests/contract/metric/`.
