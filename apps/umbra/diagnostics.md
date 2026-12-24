# umbra: messages, reports and diagnostics

This manual explains what umbra tells of a render, and how to read it. It
covers umbra's messages and log, the stats report of a run's figures, and
the hints a run ends with. It also covers what umbra writes when it
crashes, or when someone asks where it is working. The [manual](README.md)
explains how to use the `umbra` command, task by task.

## Contents

- [Messages and logging](#messages-and-logging)
- [Reporting a render's figures](#reporting-a-renders-figures)
- [Hints at the end of a run](#hints-at-the-end-of-a-run)
- [When umbra crashes](#when-umbra-crashes)
- [Where umbra is working](#where-umbra-is-working)

## Messages and logging

umbra writes its messages to stderr, one line each. It writes nothing to
stdout but results, such as the listing of `umbra devices`. umbra shows
errors, warnings, its own lines and the progress of the render. `-q`
(`--quiet`) shows errors only.

`umbra render` shows these lines:

- the coordinator node's phases;
- each product's render and denoise, each ending with its time and how
  much work it was;
- a line for each file written;
- a summary for each frame.

The summary gives the frame's passes, and the render nodes and devices that
rendered them. It gives the frame's render time. It names the slowest sync,
the slowest commit and the largest peak memory among the render nodes. Its
last line gives the coordinator node's own peak memory:

```text
Rendering output/cornell_box/final/default/cornell_box.exr: 100% (256/256 spp), 1.70 s, done.
Denoising output/cornell_box/final/default/cornell_box.exr: 100% (262,144/262,144 pixels), 104 ms, done.
Wrote output/cornell_box/final/default/cornell_box.exr
Frame default: 256 passes on 1 render node, 2 devices in 1.70 s
  slowest sync: 15 ms, render node 1 (render-01)
  slowest commit: 4 ms, render node 1 (render-01)
  peak RSS: 669 MiB, render node 1 (render-01)
  coordinator node's peak RSS: 212 MiB
```

A frame is named by its time code. A stage without time codes renders one
frame, at USD's default time. That frame is named `Frame default`.

A phase that does not finish ends its line with what it had done, and why
it ended: `failed.` on an error, `cancelled.` when the run is cancelled,
and `suspended.` when it is suspended
(see [Suspending and cancelling a render](README.md#suspending-and-cancelling-a-render)):

```text
Rendering output/cornell_box/final/default/cornell_box.exr:  12% (31/256 spp), cancelled.
Cancelled: the frame in progress is not written, and the frames written before it stay
```

A render node started with `umbra join` shows its own phases on its
machine. They are loading the stage, and each frame's sync, commit and
render:

```text
Loading stage: 100% (1/1 layers), 3 ms, 27 prims, done.
Syncing scene: 100% (13/13 prims), 15 ms, 30 triangles, 4.59 KiB, done.
Committing scene: 100% (2/2 devices), 4 ms, 62.7 KiB, done.
Rendering output/cornell_box/final/default/cornell_box.exr: 100% (256/256 spp), 1.70 s, 262,144 pixels, done.
```

The render node that `umbra render` starts shows no phases. Its coordinator
node shows the render's progress. On a terminal, the coordinator node alone
writes: two processes that write there move each other's lines. So the
render node's stderr is a pipe to the coordinator node. The coordinator node
writes each line that comes through it above the progress lines, whole, as
it writes its own. That holds for everything the render node writes on
stderr, a library's own messages included. Off a terminal, and with `-q`,
nothing is drawn in place, and both processes write on the same stderr.

A coordinator node that dies leaves no one to show its render node's lines.
The render node then ends as its connection closes, and what it writes
meanwhile is dropped.

A render ends with its cluster map (see [Clusters](README.md#clusters)). A
render may wait on something outside umbra: the disk, the network, or the
limits of a container. Such a render then ends with hints. Each hint says
which setting of the system would lift the wait (see
[Hints at the end of a run](#hints-at-the-end-of-a-run)).

`UMBRA_LOG` adds the details of umbra's work, to diagnose a problem. Its
value is a comma-separated list of entries. An entry is a level for every
component, or `<component>=<level>` for one component. An entry may end
with `:<destination>`:

```sh
UMBRA_LOG=debug umbra render scene.usda                # debug messages of everything
UMBRA_LOG=debug,gpu=trace umbra render scene.usda      # and trace messages of the GPU
UMBRA_LOG=usd=debug:/tmp/usd.log umbra render scene.usda   # appended to a file
UMBRA_LOG=debug:3 umbra render scene.usda 3>debug.log  # to file descriptor 3
```

- **Levels**: `debug` and `trace`. Only debug builds have `trace`, and the
  release image is a release build.
- **Components**: `core`, `device`, `gpu`, `usd`, `osl`, `oiio`, `ocio`,
  `oidn`, `vdb`, `osd`, `embree`, `cluster` and `ffmpeg`.
- **Destinations**: a file descriptor from 2 to 9, or the absolute path of
  a file. umbra appends the messages to the file. When umbra cannot open a
  destination, it stops before any work starts.

At `debug`, the `usd` component breaks down loading the stage and the sync.
It logs these figures:

- the bytes of the stage's layers on disk;
- the time loading spent blocked on IO, with the major page faults and the
  bytes umbra read and wrote meanwhile, then the bytes of the machine's
  network mounts when it has any (see `blocked_seconds` below);
- the prims that synced, by type, and the meshes, with how many were diced;
- each type's work, summed across the threads that sync prims in parallel,
  so it can exceed the sync's own time;
- the dicing's work, beside its wall time and the CPU time umbra used
  meanwhile, which shows how many cores refined the meshes;
- the dicing's triangles before and after;
- the bytes the host copies hold, by kind.

At `trace`, each diced mesh has a line of its own.

```text
debug: usd: layers: 1 layer, 6.27 KiB on disk (0 with no file)
debug: usd: load: blocked on IO 0 ms; 0 major faults, 0 B read, 0 B written
debug: usd: sync: 7 meshes (7 diced), 3 materials, 1 light, 1 camera, 1 render settings
debug: usd: sync work: meshes 1.36 s, materials 1 ms, lights 1 ms, cameras 0 ms, render settings 0 ms
debug: usd: dicing: 7 meshes, 1.36 s of work in 264 ms, 1.38 s of CPU, 30 → 4,653,167 triangles
debug: usd: host copies: 187 MiB: points 35.6 MiB, indices 124 MiB, primvars 26.7 MiB, instances 1 KiB, materials 1.41 KiB, lights 512 B, cameras 136 B
```

At `debug`, the `device` component breaks down the commit and each product
per device. The commit has one line per device. The line gives the bytes
the device holds after the commit, and the bytes it copied into its memory.
It gives the acceleration structures the device kept, refitted and rebuilt,
and its TLAS, each with its time. Each product's render gives each device's
sample passes, its share of them and its time. These lines and those of
`usd` come from a render node. The render node that `umbra render` starts
writes them beside the coordinator node's lines:

```text
debug: device: commit cpu0: 38.4 KiB held, 4.52 KiB copied in 0 ms; 0 structures kept, 0 refit, 8 rebuilt in 0 ms; TLAS 8 instances in 0 ms
debug: device: commit cpu1: 38.4 KiB held, 4.52 KiB copied in 0 ms; 0 structures kept, 0 refit, 8 rebuilt in 0 ms; TLAS 8 instances in 0 ms
debug: device: render output/cornell_box/final/default/cornell_box.exr cpu0: 144 passes (56%) in 2.75 s
debug: device: render output/cornell_box/final/default/cornell_box.exr cpu1: 112 passes (44%) in 2.67 s
```

At `debug`, the `device` component also checks each change set before any
device commits it. It checks the change set against the change sets before
it. An inconsistency stops the render with an internal error that names it.
Each commit then logs what the devices hold, with a digest of it. The digest
does not depend on the ids umbra gave the prims. Two renders of one stage
thus compare by their digests:

```text
debug: device: change set check: change set 1: 7 prototypes (7 instances, 30 triangles, 0 emissive), 1 light, 3 materials, 1 camera, 0 textures added, 0 updated, 0 removed
debug: device: change set check: change set 1 is consistent; it holds 7 prototypes, 1 light, 3 materials, 1 camera, 0 textures (state d33c103d7089f303)
```

At `debug`, the coordinator node's `cluster` component logs these events:

- each render node that joins, with its host, address and devices, and
  whether the coordinator node accepted it or why it refused it;
- each block of passes the coordinator node assigns, with the rate that
  sized it and the passes left to hand out;
- each render node's commit, with the devices the frame fit and those that
  sat it out;
- each render node that leaves, with the passes it returned.

At `trace`, each batch of passes a device rendered has a line after the
device's line. The line gives the batch's first pass, its passes and its
time. After each commit's line come the lines of what the commit built,
refitted or rebuilt of each prim.

To report a problem, run umbra with `UMBRA_LOG=debug` and attach what it
prints.

### The CPU and memory under a phase

On a terminal, a line between the phase's line and the IO line shows the
CPU and the memory of umbra's cgroup. In a container, the cgroup is the
container's:

```text
Rendering output/cornell_box/final/default/cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
  cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
  disk ↓150.0 ↑30.0 MB/s, 18% blocked
```

- `N% busy`: the CPU time the cgroup ran over the last second, over the
  CPUs umbra may use. Those are the lesser of the container's CPU quota
  (`--cpus`) and the CPUs umbra may run on (`--cpuset-cpus`). A CPU device
  keeps them near 100% by design, so a busy CPU is no bottleneck by
  itself.
- `N% throttled`: the share of the last second during which the CPU quota
  held the cgroup back. It shows only under a quota.
- `N% pressure`: the share of the last second during which a thread was
  ready to run and had no CPU, from the `some` line of the cgroup's
  `cpu.pressure`. Other processes on the same CPUs raise it.
- `ram N%`: the memory that only swap or the OOM killer frees, `anon` and
  `shmem` of the cgroup's `memory.stat`, now. With a memory limit
  (`--memory`), it is the share of the container's limit, not of the
  machine's RAM. Without one, it is the share of the machine's RAM. The
  page cache is left out, since the kernel drops it as needed. The sizes
  show in the devices umbra lists as it starts.
- `N% stalled`: the share of the last second during which a task waited
  for memory, from the `some` line of the cgroup's `memory.pressure`.
  Reclaim near the limit, and faults on reclaimed pages, raise it.

`throttled` and `pressure` are two figures. `throttled` says the quota is
spent. `pressure` says a thread waited for a CPU. Whether the kernel also
counts the time the quota holds the threads as pressure depends on its
version. So read `throttled` for the quota, and `pressure` for the
contention.

A figure without its source is left out: no quota gives no `throttled`,
and without the cgroup's pressure stall information there is no `pressure`
and no `stalled`. Without cgroup v2, the line is not drawn. Off a terminal,
and with `-q`, it never shows.

### The GPUs under a phase

On a terminal, on a machine with GPU devices, a line under the CPU and
memory line shows the machine's GPUs. It tells whether the GPUs hold the
phase back, and whether another process takes them:

```text
Rendering output/cornell_box/final/default/cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
  cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
  gpu 88% busy, 9% throttled, 15% others · vram 80%
  disk ↓150.0 ↑30.0 MB/s, 18% blocked
```

The render node on the machine reads each figure from the driver's NVML
(`libnvidia-ml.so.1`), over about the last second:

- `N% busy`: the share of the time a kernel ran on the GPU, NVML's
  `utilization.gpu`. A GPU that renders stays near 100%, so a busy GPU is
  no bottleneck by itself.
- `N% throttled`: the share of the time the GPU ran slowed by its power or
  thermal limit, from NVML's violation counters. The two limits may hold at
  once, so the larger of the two counts.
- `N% others`: the share of the GPU's time that processes other than
  umbra's took, from NVML's per-process utilization. Another render, a
  training job or a desktop on the same GPU raises it.
- `vram N%`: the VRAM in use over the VRAM there is, of every process. The
  sizes show in the devices umbra lists as it starts.

With several GPUs, `busy`, `throttled` and `others` are the means over the
GPUs, as `cpu N%` is over the CPUs. The VRAM sums the memory in use and the
memory there is. A single GPU in trouble shows in its device line, under a
render phase.

A figure without its source is left out. Without a GPU device, or without
NVML, the line is not drawn. `others` is left out when NVML cannot tell
umbra's process from the others. In a container, NVML names the processes
by the host's process IDs, and umbra's is not among them. A GPU whose
driver does not count a figure leaves it out too.

`throttled` and `others` say that something holds the GPUs back, and
[the bottleneck's mark](#the-bottlenecks-mark) marks them. `busy` and the
VRAM are never marked.

`umbra render` shows the GPUs of the render node it starts, those of its
own machine. `umbra join` shows its own. The line refreshes every 100 ms,
from the figures of the render node's last heartbeat, sent every second.
Off a terminal, and with `-q`, it never shows.

### The machine's IO under a phase

On a terminal, a second line under a running phase's line shows the
machine's IO. It tells whether the disk or the network holds the phase
back, while the phase runs:

```text
Rendering output/cornell_box/final/default/cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, 60% blocked
```

The line names up to two resources. Each shows once it had traffic since
the phase began, or a sampled wait (see below):

- `disk`: the machine's local disks, read and written, from
  `/proc/diskstats`. Partitions, loop and device-mapper devices count in
  their disks.
- `network`: the network file systems and umbra's connections, summed.
  - NFS counts the bytes read from and written to its servers
    (`/proc/self/mountstats`).
  - SMB counts the bytes of its shares (`/proc/fs/cifs/Stats`).
  - Other network file systems count for nothing.
  - umbra's connections are those between the coordinator node and its
    render nodes, the one `umbra render` starts included.

  A phase mostly uses one of the two. Loading the stage and writing the
  files reach the mounts. Rendering reaches the render nodes. The hints at
  the end of a run tell them apart.

↓ is in: read, or received. ↑ is out: written, or sent. Each is the rate
over the last second, and is left out when it is zero.

`N% blocked` is the share of the last second spent waiting on the
resource, capped at 100%:

- for `disk`, the largest of these shares, which may overlap:
  - the time a task of umbra's cgroup waited for IO, from the `some` line
    of the cgroup's `io.pressure`;
  - the sampled time a thread of umbra's waited on a virtiofs mount;
  - the sampled time a thread of a render node of the same machine waited
    on a virtiofs mount;
- for `network`, the largest of these shares, which may overlap:
  - the time the NFS servers took on reads and writes. Requests overlap,
    so a busy mount reaches 100%. SMB has no such time;
  - the time a send of umbra's waited for room in a full socket buffer.
    The peer, or the link, then takes the bytes slower than umbra sends
    them;
  - the sampled time a thread of umbra's waited on a FUSE network mount,
    such as `fuse.sshfs`;
  - the sampled time a thread of a render node of the same machine waited
    on a FUSE network mount.

The shares are never added: the line shows the largest. The sampled times
come from the threads of one process each (see [Sampled
waits](#sampled-waits)). No counter holds the bytes of a virtiofs or FUSE
mount. So a resource whose only sign is a sampled wait shows a rate of
zero: `disk 0.0 B/s, 43% blocked`.

Each terminal shows these sampled waits:

| Terminal | Sampled waits on its IO line |
| --- | --- |
| `umbra render` | its own process's: writing the products and the checkpoints. Those of the render node it starts: loading the stage and reading the textures. Those of any `umbra join` of the same machine in its run. |
| `umbra join` | its own process's: loading the stage and reading the textures. |

A render node's heartbeat, every second, carries the times its sampler
caught, from the moment it has the run, while it loads the stage too. Its
share is the growth between its last two heartbeats, over the time between
them. A render node counts while it is in the run or joining it, and no
more once it has left or is lost. A render node of another machine waits
on that machine's disk: its waits are not on this line.

A figure whose source is missing is left out, never shown as 0. Without
cgroup v2 or its pressure stall information, there is no `blocked` for
`disk`, unless a sample caught a wait.

The figures are the machine's, not umbra's alone, except the sampled
times, which are umbra's processes'. So a disk that another process keeps busy shows too. In a container, the disks and the mounts are
those the container sees, and the cgroup is the container's. Each terminal
shows its own machine: `umbra render` shows the coordinator node's machine,
which runs the render node it starts. `umbra join` shows the render node's
machine. The line refreshes every 100 ms, and goes when the phase writes its
last line. Off a terminal, and with `-q`, it never shows.

### The render devices under a render phase

On a terminal, a phase that renders a product (`Rendering <file>`) shows a
line for each device of the run, below the machine's lines:

```text
Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
  cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
  gpu 88% busy, 9% throttled, 15% others · vram 80%
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, 60% blocked
  render-01 cpu1   3% waiting, ram 62%, throttled: thermal
  render-02 gpu0  48% waiting, vram 29%
```

Each line names the render node by its host name, then the device. When
two render nodes share a host name, each takes its number after it:
`render-01#3`. Then come the device's figures:

- `N% waiting`: the share of the last second the device waited for passes,
  the wait in progress included.
  A device that waits lacks work: the coordinator node, the network or the
  render node's other devices hold it back. A device heard once has none
  yet.
- `ram N%` or `vram N%`: the memory in use over the memory there is. For a
  CPU device, it is the RAM of its NUMA node that only swap or the OOM
  killer frees, by every process. As on the `ram` of the CPU and memory
  line, the page cache is left out, since the kernel drops it as needed.
  For a GPU device, it is the GPU's VRAM.
- `throttled: thermal` or `throttled: power`: the device's clocks are
  slowed down by heat, or by the GPU's power cap or power brake. A CPU
  device says `thermal` when its node's cores were throttled since the last
  heartbeat, on x86 alone. Nothing shows while the clocks run free.

A figure the device cannot read is left out: a GPU's memory and slowdown
need the driver's NVML (`libnvidia-ml.so.1`), and a CPU's slowdown needs
x86's throttle counts.

The lines go by render node, in the natural order of their names
(`render-2` before `render-10`), then within a render node the CPU devices
before the GPU devices, each by index. The order holds from one redraw to
the next. At most 8 lines show. Past 8 devices, the 7 that waited most
show, in the same order, and a last line counts the rest:
`… 3 more devices, at most 2% waiting`.

Each render node sends its devices' figures to the coordinator node every
second, with its heartbeat. `umbra render` shows the devices of every
render node, the one it forks and remote ones alike. `umbra join` shows its
own. Off a terminal, and with `-q`, the lines never show.

### The bottleneck's mark

On a terminal, the figure of a resource that holds the render back is drawn
in reverse video, its foreground and background swapped. The eye then
finds the bottleneck without reading every line. Here `[...]` stands for
the reverse video:

```text
Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
  cpu 94% busy, 12% throttled, [31% pressure] · ram 68%, 3% stalled
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, [60% blocked]
  render-01 cpu1   3% waiting, ram 62%, [throttled: thermal]
```

- **Which figures.** Only the figures of waiting: `blocked`, `throttled`,
  `pressure`, `stalled`, the GPU line's `throttled` and `others`, a
  device's `waiting`, and `throttled: <reason>`. The CPU's and the GPUs'
  `busy`, a throughput, the memory used and the VRAM used are never
  marked, since a high value is normal for them.
- **When.** A share is marked once it reaches 25% of the last second, and
  unmarked once it falls below 15%. Between the two it keeps its mark, so
  the mark does not flicker at each redraw. `throttled: <reason>` is marked
  while it shows.
- **Each on its own.** Every figure over 25% is marked, with its own
  marking. Two resources may hold the render back at once.
- **Only the figure**, never the whole line, so the line still names the
  resource.

Reverse video needs no color, and reads on any theme. `NO_COLOR` leaves it
on, since it is no color. As the lines it marks, it shows only on a
terminal, and never with `-q`.

## Reporting a render's figures

Every render writes the figures of each frame to a file of its own, for a
script to read. The file is `stats.<frame>.json`, in the run directory
beside the frame's images. It holds one JSON object, on one line. The frame
is numbered as the files of a product named `$F4` are, with its fraction
kept: `stats.0001.json`, `stats.0012.5.json`. A render of the default time
writes `stats.json`.

`umbra stats <scene>` shows the files of a scene's runs for people to
read, every run of its render settings joined (see
[Reading a run's figures](README.md#reading-a-runs-figures)). A script reads
the files themselves:

```sh
umbra render scene.usda --render-settings=final --frames=1..24
jq '.render_seconds' output/scene/final/1-24/stats.*.json   # each frame's render time
jq -s 'map(.render_seconds) | add' output/scene/final/*/stats.*.json   # over every run
```

The coordinator node writes the report of a frame while the next frame
renders. It writes the file once both of these hold:

- the frame's products are written;
- every render node that rendered the frame has sent its figures of it, the
  one `umbra render` forks included.

The coordinator node writes the file whole to `stats.<frame>.json.tmp`,
then renames it. A script thus never reads half a frame under the file's
name. The files of finished frames survive a render that is interrupted. A
script can read them while the render goes on. A render killed while it
writes a file leaves at most that `.tmp` file. When a file cannot be
written, umbra says so on stderr, and the render goes on. A render of
several frames has no file of totals: its frames' files add up to it.

Each file stands alone: it says which run it measured. Each render node
sends the coordinator node its own figures of each frame once the frame is
over. The file carries them raw, under `render_nodes`. A render node's
figures of loading the stage come with the first frame it rendered. Here is
one file, wrapped for reading:

```json
{"schema": 1,
 "run": {"umbra": "0.1.0", "commit": "0fcdbdb02ceb", "scene": "shot.usda",
         "settings": "/Render/final"},
 "frame": 1001, "seconds": 31.2, "end_seconds": 40.6, "render_seconds": 30.1,
 "peak_rss_bytes": 1073741824,
 "system": {"major_faults": 0, "memory_stalled_seconds": 0,
            "memory_limit_bytes": null, "memory_limit_reached": 0,
            "cpu_limit": null, "throttled_seconds": 0, "cpus": 32,
            "cpu_pressure_seconds": 0.21, "cpu_usage_seconds": 41.3},
 "products": [{"file": "output/shot/final/1001-1100/beauty.1001.exr", "pixels": 2073600,
               "render": {"samples_per_pixel": 512, "films": 61},
               "denoise": {"seconds": 0.845, "device": "cpu"},
               "write": {"seconds": 0.096, "bytes": 33182510, "vars": 5, "channels": 15,
                         "compression": "zip", "blocked_seconds": 0.001,
                         "major_faults": 0, "read_bytes": 0,
                         "written_bytes": 33185792, "network_read_bytes": null,
                         "network_written_bytes": null}}],
 "checkpoints": [{"seconds": 1.42, "bytes": 268435456, "blocked_seconds": 0.12,
                  "major_faults": 0, "read_bytes": 0, "written_bytes": 268435456,
                  "network_read_bytes": null, "network_written_bytes": null}],
 "render_nodes": [
   {"number": 1, "host": "render-01", "passes": 384, "films": 31,
    "received_bytes": 1029701632, "rate": 12.8, "passes_returned": 0,
    "film_interval_seconds": 12.0, "film_seconds": 0.31,
    "load": {"seconds": 0.412, "layers": 3, "prims": 1204, "layer_bytes": 1288490,
             "fileless_layers": 1, "blocked_seconds": 0.002, "major_faults": 12,
             "read_bytes": 0, "written_bytes": 0,
             "network_read_bytes": 1288490188, "network_written_bytes": 0},
    "seconds": 33.4, "peak_rss_bytes": 10522669875,
    "rss_bytes": 9663676416, "uncounted_bytes": 2147483648,
    "sync": {"seconds": 2.31, "prims": 1204, "triangles": 18400000, ...},
    "commit_seconds": 3.12,
    "devices": [{"name": "cpu0", "kind": "cpu", "fit": "fits",
                 "commit": {"name": "cpu0", "seconds": 3.1, "held_bytes": 1288490188,
                            "held_by_kind": {"points_bytes": 402653184, ...}, ...},
                 "passes": 384, "dropped_samples": 0,
                 "rays": {"camera": 796262400, "bounce": 1592524800, "shadow": 1194393600},
                 "products": [{"passes": 384, "batches": 295, "batch_seconds": 0.1,
                               "seconds": 29.9, "waiting_seconds": 0.4,
                               "rays": {"camera": 796262400, "bounce": 1592524800,
                                        "shadow": 1194393600}}],
                 "waiting_seconds": 0.7, "throttled_seconds": 0,
                 "throttle_reason": null}],
    "film_wait_seconds": 0.02, "aside_wait_seconds": 0.01,
    "system": {"major_faults": 12, "memory_stalled_seconds": 0,
               "memory_limit_bytes": null, "memory_limit_reached": 0,
               "cpu_limit": null, "throttled_seconds": 0, "cpus": 32,
               "cpu_pressure_seconds": 0.4, "cpu_usage_seconds": 1052.8},
    "scene_file_system": null, "scene_file_system_kind": null},
   {"number": 2, "host": "render-02", "passes": 128, "films": 9,
    "received_bytes": 303038464, "rate": 4.3, "passes_returned": 6,
    "film_interval_seconds": 12.0, "film_seconds": 0.29,
    "lost": true, "reason": "its connection closed"}]}
```

Sizes and counts are integers, and times are seconds, as numbers. A field's
name gives its unit: `…_bytes` in bytes, `seconds` in seconds.

| Field | Meaning |
| --- | --- |
| `schema` | The version of these fields: 1. |
| `run.umbra` | umbra's version. |
| `run.commit` | The commit umbra was built from. It ends in `-dirty` when the tree had changes. It is null when unknown. |
| `run.scene` | The scene, as given on the command line. |
| `run.settings` | The path of the RenderSettings prim the render used. |
| `frame` | The frame's time code. It is null for the default time of a stage without time codes. |
| `seconds` | The frame's whole time on the coordinator node, from its announcement to the end of its last write. |
| `end_seconds` | When the frame ended, at the end of its last write, in seconds from the start of the run. The difference between two frames' values is the wall time between their ends. |
| `render_seconds` | The frame's render, from the first commit of the frame that the coordinator node receives, from any render node, to its last partial film folded. The wait for a render node to join, its start, the stage's load and the frame's sync come before the commit, and count in `seconds` alone. It is 0 when no render node commits the frame. |
| `peak_rss_bytes` | The peak memory the coordinator node held since it started, at the frame's end. |
| `system` | The coordinator node's machine over the frame, from the frame's announcement to its report. It holds the figures of `render_nodes[].system`, below. |
| `products` | The frame's render products, in the render settings' order. |
| `products[].file` | The product's file. |
| `products[].pixels` | The pixels of the product's data window. The product renders every one of them. Its denoise, when it has one, denoises every one. |
| `products[].render.samples_per_pixel` | The samples rendered for each pixel. |
| `products[].render.films` | The partial films folded into the product film. |
| `products[].denoise.seconds` | The time of denoising the product. `denoise` is absent for a product that does not denoise. |
| `products[].denoise.device` | The device that denoised the product: `cpu`, on the coordinator node. |
| `products[].write.seconds` | The time of writing the product's file. Each product writes one file. |
| `products[].write.bytes` | The size of the file written, on disk. |
| `products[].write.vars` | The product's render vars, each a layer of the file. |
| `products[].write.channels` | The channels of every layer of the file. |
| `products[].write.compression` | The compression of the file's pixels: `zip`. |
| `products[].write.blocked_seconds` | The time of the write during which umbra's cgroup was blocked on IO. umbra reads it from the cgroup's pressure stall information. It is null when umbra cannot read it. See below. |
| `products[].write.major_faults` | The page faults of the write that read their page from the disk. |
| `products[].write.read_bytes` | The bytes the write read from a block device, a local disk. A network mount's bytes never count here. |
| `products[].write.written_bytes` | The bytes the write wrote to a block device, about the file's size on a local disk. They count as they reach the page cache, before the kernel writes them to the disk. A network mount's bytes never count here. |
| `products[].write.network_read_bytes`, `network_written_bytes` | The bytes the coordinator node's machine read from and wrote to its NFS and SMB servers during the write. They are the whole machine's, summed over every such mount. They are null when the machine has no NFS or SMB mount. See below. |
| `products[].write.sampled_disk_blocked_seconds` | The sampled time of the write during which a thread of umbra's waited in a read, a write or a sync on a virtiofs mount. It is 0 when no sample caught such a wait. It is null when umbra cannot sample its threads. See [Sampled waits](#sampled-waits). |
| `products[].write.sampled_network_blocked_seconds` | The same for a FUSE network mount, such as `fuse.sshfs`. |
| `checkpoints` | Each checkpoint the coordinator node wrote since the report of the frame before, in the order it wrote them. It is empty when it wrote none. Each gives its `seconds` and the `bytes` of its file on disk. It then gives its `blocked_seconds`, `major_faults`, `read_bytes`, `written_bytes`, `network_read_bytes`, `network_written_bytes`, `sampled_disk_blocked_seconds` and `sampled_network_blocked_seconds`, as `products[].write` gives them. The `checkpoint-io` hint reads them. |
| `render_nodes` | Each render node that took part in the frame, in the order they joined. |
| `render_nodes[].number`, `host` | The render node's number in the run, and its host's name. |
| `render_nodes[].passes`, `films` | The passes the coordinator node folded from the render node's partial films of the frame, and the count of those films. |
| `render_nodes[].received_bytes` | The bytes the coordinator node received from the render node over the frame, mostly its partial films. |
| `render_nodes[].rate` | The render node's passes per second, as its partial films measured it. It is null before one measured it. |
| `render_nodes[].passes_returned` | The passes the render node held that returned to be rendered again: as it went, or as a GPU of it failed and sat out. |
| `render_nodes[].film_interval_seconds` | The render node's film interval over the frame: how often it sent the coordinator node a partial film. The coordinator node chose the interval. The value is the mean over the blocks of passes the render node was handed. It is null when it was handed none. |
| `render_nodes[].film_seconds` | What each partial film of the render node cost the coordinator node over the frame. The cost runs from the coordinator node's grant of the film to its fold, receiving included. The value is the mean over the partial films. It is null when none was folded. |
| `render_nodes[].lost`, `reason` | Present only for a render node lost during the frame, whose connection closed or went silent: `true`, and why. Such an entry holds only the fields above, the coordinator node's measures. The render node sent no figures of the frame. |
| `render_nodes[].left` | Why the render node left cleanly during the frame. It is absent when the render node stayed. |
| `render_nodes[].load.seconds` | The time the render node took to load the stage. `load` comes only with the first frame the render node rendered. |
| `render_nodes[].load.layers` | The layers composed into the stage. |
| `render_nodes[].load.prims` | The prims a render traverses: active, loaded, defined and not abstract. |
| `render_nodes[].load.layer_bytes` | The on-disk sizes of the stage's layers backed by a file, summed. |
| `render_nodes[].load.fileless_layers` | The layers backed by no file (anonymous, in memory). They count 0 in `layer_bytes`. |
| `render_nodes[].load.blocked_seconds` | The time of the load during which the render node's cgroup was blocked on IO, as for `products[].write.blocked_seconds`. |
| `render_nodes[].load.major_faults` | The page faults of the load that read their page from the disk. OpenUSD memory-maps `.usdc` layers, so these faults are its reads of them. |
| `render_nodes[].load.read_bytes` | The bytes the load read from a block device, a local disk. Those the page cache served count 0. A network mount's bytes never count here. |
| `render_nodes[].load.written_bytes` | The bytes the load wrote to a block device. |
| `render_nodes[].load.network_read_bytes`, `network_written_bytes` | The bytes the render node's machine read from and wrote to its NFS and SMB servers during the load, as for `products[].write.network_read_bytes`. The stage's layers, references and textures may lie on different mounts, so every such mount counts. |
| `render_nodes[].load.sampled_disk_blocked_seconds`, `sampled_network_blocked_seconds` | The sampled times of the load during which a thread of the render node waited on a virtiofs mount, and on a FUSE network mount, as for `products[].write.sampled_disk_blocked_seconds`. |
| `render_nodes[].seconds` | The render node's time on the frame, from the start of its sync to the frame's end. The sync runs while the frame before renders. |
| `render_nodes[].peak_rss_bytes` | The render node's own peak memory since it started. |
| `render_nodes[].rss_bytes` | The render node's memory once its devices commit the frame, while the host copies are still held. It compares with the host copies and the devices' held bytes, read at the same moment. The peak does not. |
| `render_nodes[].uncounted_bytes` | The part of `rss_bytes` that no figure counts: `rss_bytes` less `sync.host_copy_bytes` and the `held_bytes` of the CPU devices, never below 0. A GPU's bytes are not in the RSS, so they are not taken out. The rest holds the USD stage, Hydra, OSL and what the libraries keep for themselves. |
| `render_nodes[].sync.seconds` | The time of syncing the stage's prims into umbra. |
| `render_nodes[].sync.prims` | The prims synced: every prim on the first frame, and those that changed on a later one. |
| `render_nodes[].sync.triangles` | The triangles of the meshes synced, a subdivided mesh's after dicing. |
| `render_nodes[].sync.host_copy_bytes` | The bytes the host copies of the synced prims hold, before they go to the devices: the sum of `sync.host_copies`. |
| `render_nodes[].sync.host_copies` | Those bytes by kind: `points_bytes`, the meshes' points; `indices_bytes`, their triangles and other indices; `primvars_bytes`, the values of their primvars and normals, and of their instances' primvars; `instances_bytes`, the transforms of the meshes' and lights' instances; `materials_bytes`, `lights_bytes` and `cameras_bytes`. |
| `render_nodes[].sync.prim_types` | The syncs of each type of prim: `meshes`, `materials`, `lights`, `cameras`, `instancers`, `settings` (the RenderSettings prims) and `unsupported` (the rprims of the types umbra does not take). Each type gives the `prims` synced and their `work_seconds`. `work_seconds` sums their times across the threads that sync in parallel, so it can exceed `sync.seconds`. |
| `render_nodes[].sync.dicing` | The subdivided meshes diced: `meshes`, their count; `work_seconds`, summed as above; `seconds`, from the first dicing's start to the last one's end; `cpu_seconds`, the CPU time umbra used over those seconds on every thread, which shows how many cores diced; `cage_triangles` before dicing and `triangles` after. |
| `render_nodes[].commit_seconds` | The render node's commit of the frame: the build of the change set, then the commit of its slowest device. |
| `render_nodes[].devices` | Each device of the render node: its `name`; its `kind`, `cpu` or `gpu`; its `fit`, `fits` when the frame's data fit it, `sat_out` when it sat the frame out; its `commit`, below; the `passes` it rendered; its `dropped_samples`, the samples it dropped as NaN or infinite; its `rays`, the rays it traced summed over its products, null when it rendered no product; its render of each product, in their order, under `products`; its `waiting_seconds` over the frame; and its `throttled_seconds`, the time its clocks were slowed down over the frame, with the `throttle_reason` that slowed them longest, `thermal` or `power`, null when they were not slowed down. Each entry of `products` gives its `passes`, the `batches` it took them in, and `batch_seconds`, the mean time of one, null without any. It also gives its `seconds` and, of those, its `waiting_seconds`, and its `rays`. `rays` counts the rays by kind (`include/umbra/contract/pass/ray_counts.h`): `camera`, one per sample; `bounce`, the rays a path goes on along after it meets a surface; and `shadow`, the rays toward the lights. Rays per sample tell how deep the paths went, and rays per second how fast the device traced. A sample is dropped whole before it reaches the film, so one NaN or infinity cannot spoil a pixel. The pixel keeps the mean of its other samples. A frame that dropped any logs a warning with their total and the device that dropped the most: `Frame 1001: 37 samples dropped as NaN or infinite (most on render node 2 (render-02) cpu1)`. A sample dropped comes from a fault in a shader or the scene. A device waits when it has no pass to render while the frame is current. It waits for a block of passes or for a product to end. Once it leaves the frame's last product, it waits until the frame ends. The sync, the commit and a frame the device sat out are no waits. |
| `render_nodes[].devices[].commit` | The device's commit: its `name` and the `seconds` it took, then the parts of that time below. |
| `render_nodes[].devices[].commit.held_bytes` | The bytes the device's own allocations hold after the commit: its render data and its image. They include what Embree or CUDA allocate for the device. |
| `render_nodes[].devices[].commit.held_by_kind` | Those bytes by kind, which sum to `held_bytes`. The first seven are the kinds of `sync.host_copies`, as the device holds them: `points_bytes`, `indices_bytes`, `primvars_bytes`, `instances_bytes`, `materials_bytes`, `lights_bytes` and `cameras_bytes`. Then come `textures_bytes` and `structures_bytes`, the acceleration structures and their scratch memory. `films_bytes` holds the film's planes, the sampler's cache and the spectral tables. `paths_bytes` holds the paths in flight, their queues and what launches them. A device allocates its film and paths at its first render, so they count from the second frame's commit on. |
| `render_nodes[].devices[].commit.copied_bytes` | The bytes the commit copied or uploaded into the device's memory. They are almost none for a scene that did not change. |
| `render_nodes[].devices[].commit.copy_seconds` | The time of the rest of the commit: the copies or uploads, and the waits for them. |
| `render_nodes[].devices[].commit.structures_kept` | The acceleration structures of meshes and lights the device kept as they were. |
| `render_nodes[].devices[].commit.structures_refit` | The structures the device refitted to points that moved. |
| `render_nodes[].devices[].commit.structures_rebuilt` | The structures the device built anew, for the first time or again. |
| `render_nodes[].devices[].commit.structures_seconds` | The time of the refits and builds. |
| `render_nodes[].devices[].commit.tlas_instances` | The instances of the TLAS. The device rebuilds the TLAS at every commit. |
| `render_nodes[].devices[].commit.tlas_seconds` | The time of that rebuild. |
| `render_nodes[].film_wait_seconds` | The film wait, summed over the render node's devices. A device waited for passes with none at hand, while a partial film of theirs went out. That send may have held the frame open. The `network-buffer` hint reads it. |
| `render_nodes[].aside_wait_seconds` | The aside wait, summed over the render node's devices. A device waited after it stepped aside, while a partial film of theirs went out. A slower device steps aside to leave a product's tail to faster ones. They render meanwhile, so no hint reads it. |
| `render_nodes[].system` | The render node's machine over the frame, as the hints read it. A figure is null where umbra cannot read it. `major_faults` counts umbra's page faults that read their page from the disk. `memory_limit_bytes` is the cgroup's memory limit, null without one, and `memory_limit_reached` the times the cgroup reached it. `cpu_limit` is the cgroup's CPU limit, in CPUs, null without one, and `throttled_seconds` the time it held the cgroup back. `cpus` counts the CPUs umbra may run on. `memory_stalled_seconds` and `cpu_pressure_seconds` are the `some` totals of the cgroup's `memory.pressure` and `cpu.pressure` over the frame: the time a task waited for memory, and the time a task was ready to run and had no CPU. `cpu_usage_seconds` is the CPU time the cgroup's threads ran, from its `cpu.stat`, on every CPU. See below. |
| `render_nodes[].scene_file_system` | The type of the mount the scene's file is on, as the render node sees it: `nfs`, `smb`, `fuse.sshfs`, `virtiofs`. It is null on a local disk. See [File systems](#file-systems) below. |
| `render_nodes[].scene_file_system_kind` | The kind of that mount: `network` or `other`. It is null on a local disk. |
| `hints` | The hints the frame fired (see [Hints at the end of a run](#hints-at-the-end-of-a-run)). Each hint gives its `rule`, the `figures` it read, by name, and its `finding` and `remedy`, as the log writes them. A hint about one render node names it in `render_node`, by its host's name. A hint about one device names it in `device` too. `hints` is absent when the frame fired none. |

The time blocked on IO tells a load or a write that waited on the disk from
one that parsed or compressed. Take a large share of `seconds` in
`blocked_seconds`, with a high `read_bytes` or `major_faults`. It means a
slow, cold or throttled disk. A share near zero, from a warm page cache,
means the time went to umbra's own work.

The figure is the wall time during which at least one task of umbra's
cgroup (v2) was stalled on IO. umbra reads it from the `io.pressure` file
of that cgroup. In a container, the cgroup is the container's, and the time
is umbra's. Outside a container, the cgroup is the user's session. The IO
of every other process of the session in the same span then counts too.
Without cgroup v2, or with the kernel's pressure stall information
disabled, the figure is `null`. The other three figures are still given.
They are umbra's own wherever it runs.

`read_bytes` and `written_bytes` count block IO only: the bytes that reach
a block device, a local disk. A network file system is no block device. A
stage loaded from NFS waits on the network, so its `blocked_seconds` grows.
Yet its `read_bytes` stays near 0. `network_read_bytes` and
`network_written_bytes` give those bytes instead:

- For NFS, umbra reads `/proc/self/mountstats`. It sums the bytes read from
  and written to the server, from the `bytes:` line of each `nfs` and
  `nfs4` mount. Reads the page cache served do not count.
- For SMB, umbra reads `/proc/fs/cifs/Stats`, when the kernel has the
  `cifs` module. It sums the `Bytes read` and `Bytes written` of each
  share.

The kernel counts these bytes per mount, not per process. So they are the
whole machine's: another process reading the same mount in the same span
counts too. umbra sums every NFS and SMB mount it sees, not only the
scene's. In a container, it sees the container's NFS mounts and every SMB
share of the machine. It ignores SMB 1, whose shares print no such line.
A mount that goes away during the phase counts 0. Any other file system,
FUSE or virtiofs among them, has no such counter. On a machine with no NFS
or SMB mount, both figures are `null`.

The pressure figures and `cpu_usage_seconds` come from the files the live
progress reads (see [The CPU and memory under a
phase](#the-cpu-and-memory-under-a-phase)). They are the machine's, not
umbra's own: they come from umbra's cgroup, as `blocked_seconds` does. In
a container, the cgroup is the container's. Outside a container, it is the
user's session, so every other process of the session counts too. A frame's
`throttled_seconds` of a device comes from the render node's heartbeats,
which say every second whether each device is slowed down, as its device
line shows it (see [The render devices under a render
phase](#the-render-devices-under-a-render-phase)). Each heartbeat that says
so counts the time since the heartbeat before. A device that cannot tell,
such as a CPU device on Arm or a GPU without NVML, gives null for both
figures.

### File systems

umbra tells three kinds of file system apart, by the type of the mount that
holds a file. It reads the type in `/proc/self/mountinfo`, a FUSE file
system's with its subtype (`fuse.sshfs`). The mount that holds a file is
the one whose mount point is the longest prefix of the file's real path. A
file that does not exist yet, as a product before its write, is on its
directory's mount.

- A local disk: a file system on a block device, such as `ext4` or `xfs`.
  `tmpfs`, `ramfs`, `overlay` and `zfs` count as local disks too. Its reads and
  writes count in `read_bytes` and `written_bytes`.
- A network mount: `nfs` and `nfs4`, named `nfs`; `cifs` and `smb3`, named
  `smb`; `ceph`, `lustre` and `9p`; and the FUSE file systems that reach a
  server: `fuse.sshfs`, `fuse.s3fs`, `fuse.gcsfuse`, `fuse.rclone` and
  `fuse.juicefs`.
- An other mount: `virtiofs`, any other FUSE file system (`fuse`,
  `fuseblk`, `fuse.<subtype>`), and any file system with no block device
  behind it that is neither of the above. No counter of umbra holds its
  bytes.

When umbra cannot read `mountinfo`, every file is on a local disk.

On a FUSE or virtiofs mount, `io.pressure` counts only part of the waits.
A buffered read that the kernel reads ahead waits on the page cache, and
counts. A read or write that waits on the FUSE server itself does not: a
direct read, a random read, a write, or an open. So `blocked_seconds`
understates a phase on such a mount. The sampled times count those reads
and writes.

### Sampled waits

umbra samples its own threads to count the waits that `io.pressure`
misses. A thread of each process, `wait sampler`, looks at every other
thread of the process. It reads the thread's state and its system call in
`/proc/self/task/<tid>/stat` and `/proc/self/task/<tid>/syscall`. A look
catches a wait when three things hold:

- the thread sleeps;
- the thread is in a read, a write or a sync of a file descriptor, such as
  `read`, `pread64`, `writev` or `fsync`;
- the descriptor's file is on a virtiofs mount or a FUSE network mount.

| The file is on | The wait counts in |
| --- | --- |
| `virtiofs` | `sampled_disk_blocked_seconds`, and the IO line's `disk` |
| `fuse.sshfs`, `fuse.s3fs`, `fuse.gcsfuse`, `fuse.rclone`, `fuse.juicefs` | `sampled_network_blocked_seconds`, and the IO line's `network` |
| any other file system | neither |

Each look that catches a wait counts the time to the next look, one
interval at most, however many threads wait. So a sampled time is a wall
time, as `blocked_seconds` is, and the two compare. They may overlap, so
they do not add up.

| While | A look every |
| --- | --- |
| umbra loads the stage, writes a product or writes a checkpoint | 10 ms |
| a render node's devices render | 100 ms |

The resolution of a figure is one interval. A wait shorter than an interval
is caught in proportion to its length. On a busy machine, the sampler's
thread runs late and takes fewer looks, so the figure understates. The
sampler runs with or without a terminal, and with `-q`.

The samples miss three waits:

- A page fault of a memory-mapped file is no system call. OpenUSD maps
  `.usdc` layers, so a load of them shows in `major_faults` and in
  `blocked_seconds` alone.
- A call that takes a path, such as an open or a `stat`, names no file
  descriptor.
- A thread of another process than umbra's. Each process of umbra
  samples its own threads. A render node's heartbeats carry its sampled
  times to its coordinator node, whose IO line counts those of the render
  nodes of its machine (see [The machine's IO under a
  phase](#the-machines-io-under-a-phase)). A render node's load's sampled
  times reach the report and the `load-io` hint.

Where the kernel hides a thread's system call from the process, as under
some security profiles, the sampled figures are null.

`schema` is 1 while umbra's version is 0.X.Y. A release of 0.X.Y may add,
rename or remove a field, or change what it holds, and `schema` stays 1. A
script reads the files of the release it was written for. From 1.0, a new
field keeps `schema`, and any other change bumps it.

## Hints at the end of a run

A render that waited on something outside umbra ends with hints. Each hint
says what held the render back, the figures that show it, and which setting
of the system would lift it. A render whose own settings held it back ends
with hints too: too many devices for its passes, or a device that renders
too little to pay for itself. The coordinator node reads every hint:

- the hints of a machine, once for the coordinator node's own machine, and
  once for each render node, from the figures it sent;
- `checkpoint-io`, for the checkpoints the coordinator node wrote;
- `device-throttled` and `device-share`, once for each device of each
  render node;
- the hints of the network and `film-interval`, once for each render node's
  connection;
- `too-few-passes`, once per frame.

A hint about a render node's machine names the render node. A hint about
a device names the device and its render node.

The hints come after the cluster map, at info. Each hint appears once,
however many frames fired it. Each line starts with `hint:`, and the remedy
is indented under it:

```text
hint: the container's CPU limit, 4 CPUs, held umbra back 12.00 s of the frame's 40.00 s (30%); its threads may run on 32 CPUs.
      Give the container the CPUs umbra runs on:
      podman run --cpus=32 ...
```

A hint fires only when a figure of the render and a figure of the system
agree on the cause. A phase shorter than a second fires no hint. On a
healthy machine, a render ends with no hint. This table lists the rules by
the names the report gives them:

| Rule | Fires when | Remedy |
| --- | --- | --- |
| `memory-limit` | The frame took 1,000 major page faults or more while umbra's cgroup reached its memory limit. | A memory limit for the container of 1.5 times the larger of the peak RSS and the limit, in GiB: `podman run --memory=24g`. |
| `memory-stall` | The cgroup's `memory.pressure` `some` was 10% of the frame or more, and the frame took 1,000 major page faults or more. The cgroup did not reach its memory limit, so `memory-limit` does not fire: the machine, not the container, is short of memory. | The processes that hold the memory: `ps -eo rss,comm --sort=-rss`. The swap: `si` and `so` in `vmstat 1`. |
| `cpu-limit` | The cgroup's CPU limit, below the CPUs umbra may run on, throttled umbra 10% of the frame or more. | A CPU limit of the CPUs umbra may run on: `podman run --cpus=32`. |
| `cpu-pressure` | The cgroup's `cpu.pressure` `some` was 10% of the frame or more, while the cgroup used under 90% of the CPUs it may use: the lesser of its CPU limit and the CPUs it may run on. `cpu-limit` does not fire. Other processes took the CPUs umbra waited for. When umbra keeps every CPU busy, its own threads explain the pressure, and the rule stays quiet. | The processes that take the CPUs: `top -o %CPU`. Or umbra alone on the machine. |
| `load-io` | Loading the stage was blocked on IO half its time or more. The time blocked is the larger of `blocked_seconds` and the sampled time of the resource the file is on: `sampled_disk_blocked_seconds` on virtiofs, `sampled_network_blocked_seconds` on a FUSE network mount (see [Sampled waits](#sampled-waits)). Meanwhile umbra read from the disk, or the stage's file is on a network mount or an other mount (see [File systems](#file-systems)). The finding names the mount: `its file is on a network mount (nfs)`, `its file is on a virtiofs mount`. | On a network mount: a copy of the scene on a local disk, or the commands that measure the mount's throughput (`dd`) and the link's speed (`ethtool`). On an other mount: a copy of the scene on a local disk, or `dd`. On a disk: `iostat -x 1`, whose `r_await` is the disk's latency. |
| `write-io` | Writing a product was blocked on IO half its time or more, under the same conditions as `load-io`, with umbra writing. | As `load-io`, for the file written. On a network mount: a local disk for the run, or `dd` and `ethtool`. On an other mount: a local disk for the run, or `dd`. On a disk: `w_await`. |
| `checkpoint-io` | Writing a checkpoint was blocked on IO half its time or more, under the same conditions as `write-io`, its other mount included. A frame fires it once, for the first of its checkpoints that does. | As `write-io`: a run directory on a local disk. On a network mount, `dd` and `ethtool`. On an other mount, `dd`. On a disk, `iostat -x 1`'s `w_await`. |
| `device-throttled` | A device's clocks were slowed down 10% of its render time or more, as its render node's heartbeats said. The hint names the device, its render node and the reason that slowed it down longest: `thermal`, too hot, or `power`, at its power cap or under a power brake. | `thermal`: the machine's cooling, `sensors` or `nvidia-smi -q -d TEMPERATURE`. `power`: the GPU's power limit, `nvidia-smi -q -d POWER`, raised with `nvidia-smi -pl` up to its maximum. |
| `device-share` | A device rendered under 5% as many of the frame's passes as the fastest device of its render node, among the devices the frame fit. The fastest device rendered 20 passes or more, and the render node's devices rendered for a second or more. Each device takes passes as fast as it renders them, so few passes are a slow device. Its host thread, its cores and its film then cost the fastest device more than it renders. The figures are the `device_passes`, the `fastest_device_passes`, the `render_node_passes` and the `render_seconds`. The hint names the device and its render node. | The render node's other devices alone: `--devices=gpu0`, on `umbra render` or on `umbra join` of that render node. umbra never leaves a device out on its own. |
| `network-buffer` | A render node's devices waited for passes, with none at hand, 10% of their render time or more, while a partial film of theirs was still being sent. Meanwhile the render node's kernel or the coordinator node's caps the connection's buffer below the size umbra wants for it. | The kernel's limits raised to that size, on the coordinator node's machine and the render node's: `sysctl -w net.core.rmem_max=6250000 net.core.wmem_max=6250000`. |
| `retransmissions` | 1% or more of the TCP segments sent to a render node in the frame, and 100 or more, were sent again. | The commands that find the link's errors: `ethtool -S`, `ip link show` and `tracepath` to the render node. |
| `film-interval` | Keeping a render node's partial films within a tenth of the coordinator node's time needed a film interval beyond a minute. The coordinator node held the interval at a minute, so the partial films took more of its time. The figures are the mean `film_seconds` of a partial film, and `fold_seconds`, its part spent folding. The rest went to receiving. The figures also give `film_interval_wanted_seconds` and the `render_nodes` the interval was chosen among. The hint says whether receiving or folding took most of a partial film's time. | For a render of several frames, a render farm: the frames split across machines or smaller clusters, each rendering its own with `--frames=A..B`. For a render of one frame, fewer render nodes joined to `--cluster`: as many as keep the partial films within a tenth of the coordinator node's time. |
| `too-few-passes` | The frame had fewer passes than devices it fit, and its render took a second or more. A frame's passes are its products' samples per pixel, summed. Some devices had nothing to render. The figures are the `passes`, the `devices` and the `idle_devices`. | Fewer render nodes joined to `--cluster`: as many as suffice, those with the most devices first, from the devices they announced. Or the frames spread over machines, with `--frames=A..B` on each. |

A remedy gives a value only when the value follows from what umbra
measured. Some remedies depend on what umbra cannot measure, such as a
disk's throughput. Such a remedy gives the commands that measure it. umbra
never changes the system, and never runs the commands it suggests. Each
frame's stats file also carries the hints that frame fired, under `hints`.

## When umbra crashes

When umbra dies on a fatal signal, it first writes a report on stderr, and
only there. The fatal signals are SIGSEGV, SIGILL, SIGBUS, SIGFPE and
SIGABRT:

```text
umbra crashed: SIGILL: illegal opcode
  fault address 0xffff8a024444, pc 0xffff8a024444
umbra version 0.1.0 (Release, armv8.2-a+fp16+dotprod+rcpc)
stack, innermost first:
  #0 0xffff8a024444 (/opt/umbra/lib/libOpenImageDenoise_device_cpu.so.2.5.1+0x24444)
  ... (callers unknown: the unwinder found no call frame information for this frame)
objects:
  /opt/umbra/lib/libOpenImageDenoise_device_cpu.so.2.5.1
```

The report reads from top to bottom:

1. The first lines name the signal, its reason, and where it struck.
2. Then come umbra's version and build.
3. Then comes the stack, innermost first. Each frame gives the file it lies
   in, its offset there, and the function with the frame's offset in it:
   `umbra::render::backend::pixel::SamplePixelFilter()+0x3e`.

Function names leave out their parameters and template arguments (`<>`). A
frame in a library that keeps no symbols has no function. At most, it has
the function the library exports around it. Code built without call frame
information ends the stack at its frame, as above. Some of the denoiser's
code is built that way. With the build ID and the offsets, umbra's
developers find the file and line of each frame. Copy the whole report into
a bug report.

After the report, umbra dies of the signal as it would without the report.
The shell says so (`Illegal instruction (core dumped)`). The exit status is
128 + the signal. A render's run is left failed, and running the render
again resumes it.

The render node that `umbra render` starts reports its own crash. On a
terminal, its report takes the pipe to the coordinator node, which shows it
whole above the progress lines. The coordinator node then says that it lost
the render node.

## Where umbra is working

Send SIGUSR1 to a running umbra to see where it is working, such as in a
render that seems stuck or slow. umbra writes the stacks of all its threads
on stderr, and only there. Then it carries on as if nothing had happened:

```sh
kill -USR1 <pid>
pkill -USR1 -x umbra    # every umbra of the machine, a container's included
```

```text
umbra 0.1.0 (Release, armv8.2-a+fp16+dotprod+rcpc): stacks of 14 threads on SIGUSR1, pid 4242, 12:03:41 UTC
thread 4242 (umbra):
  #0 0xffff8a1b2c3c (/usr/lib/aarch64-linux-gnu/libc.so.6+0x95aac)
  #1 0xffff8a1b5f1f (/usr/lib/aarch64-linux-gnu/libc.so.6+0x98f1f) pthread_cond_wait+0x1ff
  #2 0xffff8a3c1a7b (/opt/umbra/lib/libc++.so.1+0xa1a7b) std::__1::condition_variable::wait()+0x1b
  #3 0xaaaab1c2d3e3 (/opt/umbra/bin/umbra+0x1d3e3) umbra::device::pipeline::(anonymous namespace)::FrameSchedule::AwaitLeft()+0x64
  ...
thread 4250 (tbb-worker-3):
  #0 0xffff7e123456 (/opt/umbra/lib/libOpenImageDenoise_device_cpu.so.2.5.1+0x24448)
  ...
thread 4261 (accept): no answer
objects:
  /usr/lib/aarch64-linux-gnu/libc.so.6 build ID a2f2...
  /opt/umbra/bin/umbra build ID 3f9a...
```

The first line gives umbra's version and build, the number of threads, the
process and the time, in UTC. Then comes each thread, with its ID and its
name. A thread's name says what it does: `accept`, `progress`,
`tbb-worker-3`. `top -H` shows the same names. Each thread's stack follows,
innermost first, each frame with its function, as in a crash report. A
thread that does not answer within three seconds is listed with
`no answer`. A report shows one moment. Send SIGUSR1 again a little later
to see whether the threads have moved.

In the terminal, Ctrl-\ (SIGQUIT) writes the same report, then ends umbra.
umbra dies of SIGQUIT, with a core dump, and the shell's exit status
is 131. Ctrl-\ ends an umbra that no longer answers Ctrl-C. Its report
tells where umbra hung: copy it into a bug report.

`umbra render` is two processes, and each reports its own threads. The
first line of a report names its process:

- SIGUSR1 reaches the process it is sent to. `pkill -USR1 -x umbra` reaches
  both. On a terminal, the report of the render node shows above the
  progress lines, as its other lines do.
- Ctrl-\ reaches both. The coordinator node writes its report and dies.
  Its render node writes its own on the terminal itself, since no one is
  left to show it. It first waits for the coordinator node to end, five
  seconds at most, so the two reports follow each other.
