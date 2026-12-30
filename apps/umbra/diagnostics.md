# umbra: messages, reports and diagnostics

This manual explains what umbra tells you of a render, and how to read it: its
messages, the figures it measures, and the hints that say what slowed it
down. It also explains what umbra writes when it crashes, or when you ask
where it is working. The [manual](README.md) explains how to use the `umbra`
command, task by task. Its section [The words of this
manual](README.md#the-words-of-this-manual) explains words such as stage,
render node and sample pass.

These words are about the machine:

- **Cgroup**: a group of processes to which Linux gives limits on CPU and
  memory, and whose use it counts. A container is one cgroup. Outside a
  container, umbra is usually in the cgroup of your login session, with the
  other programs you started there. Version 2 of cgroups gives the figures of
  this manual.
- **RSS**: resident set size, the memory of a process that is in RAM.
- **Page fault**: Linux handles memory in pages, blocks of 4 KiB on most
  machines. A page fault is a program that touches a page that is not in its
  memory. It is a **major** one when the page has to come from a disk or a
  network, which is slow.
- **Page cache**: the files that Linux keeps in the RAM that no program
  needs, so that they need not be read twice.
- **Mount**: a file system that Linux shows under a directory. The files of a
  network mount are on another machine, a server. NFS and SMB are the common
  kinds. FUSE lets a program serve the files, such as `sshfs`. virtiofs
  gives a virtual machine the files of the machine it runs on.
- **NUMA node**: a group of CPU cores with memory of their own.

## Contents

- [Messages and logging](#messages-and-logging)
- [Reporting a render's figures](#reporting-a-renders-figures)
- [Hints at the end of a run](#hints-at-the-end-of-a-run)
- [The memory a frame takes](#the-memory-a-frame-takes)
- [When umbra crashes](#when-umbra-crashes)
- [Where umbra is working](#where-umbra-is-working)

## Messages and logging

umbra writes its messages to stderr, one line each. It shows errors,
warnings, its own lines and the progress of the render. `-q` (`--quiet`)
shows errors only. stdout holds nothing but results, such as the list of
`umbra devices`, so that a script can read them.

`umbra render` shows these lines:

- the coordinator node's phases;
- a guided frame's learning phase, which counts the passes of its small
  images over every round and camera, and ends with its samples, the field's
  regions and its size (see [Path guiding](README.md#path-guiding));
- each product's render, ending with its time and how much work it was;
- a line for each file written;
- a summary for each frame.

The summary gives the sample passes of the frame, the render nodes and
devices that rendered them, and the time of the render. Two steps come before
the render, on each render node: the **sync** reads what changed in the scene,
and the **commit** copies it into the memory of the devices. The summary names
the slowest of each, and the largest peak memory among the render nodes. Its
last line gives the peak memory of the coordinator node itself:

```text
Learning light: 100% (8/8 passes), 412 ms, 61,440 samples, 34 regions, 98.6 KiB, done.
Rendering output/cornell_box/final/default/cornell_box.exr: 100% (256/256 spp), 1.70 s, done.
Wrote output/cornell_box/final/default/cornell_box.exr
Frame default: 256 passes on 1 render node, 2 devices in 1.70 s
  learning: 412 ms, guided
  slowest sync: 15 ms, render node 1 (render-01)
  slowest commit: 4 ms, render node 1 (render-01)
  peak RSS: 669 MiB, render node 1 (render-01)
  coordinator node's peak RSS: 212 MiB
```

A frame is named by its time code. A stage without time codes renders one
frame, at USD's default time. That frame is named `Frame default`. The
learning phase of frame 12 is `Learning light for frame 12`, and that of the
default time is `Learning light`. The summary's `learning` line gives the
phase's time, which the render's leaves out. A frame whose learning phase
found no light says `learning: 412 ms, unguided, no light found`. An unguided
frame has no `learning` line.

Path guiding adds three messages:

- the error that ends a run before it renders, when its stage turns path
  guiding on and the run has no render node of its own, with
  `--devices=none,cpu` or `--devices=none,gpu`. It says the two ways out: give
  the coordinator node devices, or turn path guiding off;
- a warning that a frame renders unguided because its learning phase found no
  light;
- the error that ends a run whose learning phase fails: `the learning phase of
  frame N failed: <why>`. A run with checkpoints writes the frame's checkpoint
  first, and the error ends with where it is. One such `<why>` is a render
  node that `sent no light sample of round R for 15 s`: its device hangs.

The render products add two messages, as the run starts:

- a warning of each product that `umbra denoise` cannot denoise, since it has
  the color and lacks the albedo, the normal or both (see
  [Denoising the frames](README.md#denoising-the-frames)). It names the
  product, or the implicit product of the settings, and what it lacks:
  `render product /Render/beauty lacks the albedo and the normal, so umbra
  denoise cannot denoise it`. The run goes on;
- the error that ends a run whose render var takes a name that umbra keeps for
  the layers that it adds, one that starts with `umbra` and an uppercase
  letter: `render product /Render/beauty: render var 'umbraDenoise' has a name
  that umbra keeps for the layers that it adds, those that start with umbra
  and an uppercase letter; rename it`.

A device that runs out of memory as it commits a frame sits out that frame and
the rest of the run, and the other devices render on. Its render node warns
with what filled the memory: the bytes the device held as it failed, of all its
memory when the device knows it, and the three largest kinds of them, largest
first. The kinds are those of `held_by_kind` (see [The fields of the
file](#the-fields-of-the-file)). A kind that holds nothing is left out:

```text
warning: gpu0 ran out of memory: out of memory; it held 14.1 GiB of its 16 GiB: textures 9.2 GiB, structures 3 GiB, points 1.1 GiB; it sits out the rest of the run
```

When a frame fits no device of any render node, the run ends with an error
that names the frame, what each device held as it ran out, and the bytes of the
frame's changes, the host copies of its sync, with their largest kinds. The
largest kinds say what to cut: textures, the triangles of a mesh that dices
finely, or the instances.

```text
error: frame 12 fits no device of any render node in the run: every device sat it out, its memory too small for the frame's render data; gpu0 of render-01 held 14.1 GiB: textures 9.2 GiB, structures 3 GiB, points 1.1 GiB; the frame's changes hold 2.3 GiB: points 1.4 GiB, indices 700 MiB, primvars 200 MiB
```

A phase that does not finish ends its line with what it had done, and why
it ended: `failed.` on an error, `cancelled.` when the run is cancelled,
and `suspended.` when it is suspended
(see [Suspending and cancelling a render](README.md#suspending-and-cancelling-a-render)):

```text
Rendering output/cornell_box/final/default/cornell_box.exr:  12% (31/256 spp), cancelled.
Cancelled: the frame in progress is not written, and every file that was there before stays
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
node shows the render's progress. On a terminal, two processes that write at
once would spoil each other's progress lines. So the coordinator node writes
for both. It shows each line of the render node above the progress lines,
whole, those of the libraries included. When stderr is not a terminal, and
with `-q`, there are no progress lines to spoil, and both processes write on
the same stderr.

When a coordinator node dies, no one is left to show the lines of its render
node. The render node then ends too, and what it writes meanwhile is lost.

A render ends with its cluster map, which says what each render node and
device rendered (see [Clusters](README.md#clusters)). When something held the
render back, such as the disk, the network or the limits of a container, it
also ends with hints. Each hint says what it was and what to do about it (see
[Hints at the end of a run](#hints-at-the-end-of-a-run)).

When something goes wrong, you may need more. The variable `UMBRA_LOG` adds
the details of umbra's work. Its value is a list of entries, separated by
commas. An entry is a level for all of umbra, or `<component>=<level>` for one
part of it. An entry may end with `:<destination>`:

```sh
UMBRA_LOG=debug umbra render scene.usda                # debug messages of everything
UMBRA_LOG=debug,gpu=trace umbra render scene.usda      # and trace messages of the GPU
UMBRA_LOG=usd=debug:/tmp/usd.log umbra render scene.usda   # appended to a file
UMBRA_LOG=debug:3 umbra render scene.usda 3>debug.log  # to file descriptor 3
```

- **Levels**: `debug` and `trace`. Only debug builds have `trace`, and the
  release image is a release build.
- **Components**: `core`, `device`, `gpu`, `usd`, `osl`, `oiio`, `ocio`,
  `oidn`, `vdb`, `osd`, `embree`, `cluster`, `ffmpeg` and `pgl`.
- **Destinations**: a file descriptor from 2 to 9, or the absolute path of
  a file. umbra appends the messages to the file. When umbra cannot open a
  destination, it stops before any work starts.

**The scene.** At `debug`, the component `usd` says how the load of the stage
and the sync went. It logs these figures:

- the bytes of the stage's layers on disk;
- the time that the load was blocked on IO, its major page faults, and the
  bytes umbra read and wrote meanwhile. Then come the bytes of the machine's
  network mounts, when it has any;
- the prims that synced, by type, and how many of the meshes were **diced**.
  To dice a mesh is to cut a smooth surface into small triangles;
- the work of each type, summed over the threads that work at once. So it can
  be more than the time of the sync;
- the work of the dicing, the time it took, and the CPU time that umbra used
  meanwhile. The CPU time over the time it took says how many cores worked. In
  the example below, 1.38 s in 264 ms is about 5 cores;
- the triangles before and after the dicing;
- the bytes of the **host copies**, by kind. A host copy is a prim in umbra's
  own form, in the RAM, before the devices copy it.

At `trace`, each diced mesh has a line of its own. The lines at `debug` are
like these:

```text
debug: usd: layers: 1 layer, 6.27 KiB on disk (0 with no file)
debug: usd: load: blocked on IO 0 ms; 0 major faults, 0 B read, 0 B written
debug: usd: sync: 7 meshes (7 diced), 3 materials, 1 light, 1 camera, 1 render settings
debug: usd: sync work: meshes 1.36 s, materials 1 ms, lights 1 ms, cameras 0 ms, render settings 0 ms
debug: usd: dicing: 7 meshes, 1.36 s of work in 264 ms, 1.38 s of CPU, 30 → 4,653,167 triangles
debug: usd: host copies: 187 MiB: points 35.6 MiB, indices 124 MiB, primvars 26.7 MiB, instances 1 KiB, materials 1.41 KiB, lights 512 B, cameras 136 B
```

**The devices.** At `debug`, the component `device` says how each commit and
each render went, with a line per device:

- The line of a commit gives the bytes that the device holds after it, and
  those it copied into its memory. It then counts the **acceleration
  structures**. Each sorts the triangles of a mesh into boxes, so that a
  device finds what a ray meets without a look at each triangle. The device
  keeps the structure of a mesh that did not change, refits (adjusts) that of
  a mesh that moved, or rebuilds it. The TLAS is the structure over all the
  objects of the scene.
- The line of a render gives the sample passes that the device rendered, its
  share of them, and its time.

These lines and those of `usd` come from a render node. Those of the render
node that `umbra render` starts show among the coordinator node's own:

```text
debug: device: commit cpu0: 38.4 KiB held, 4.52 KiB copied in 0 ms; 0 structures kept, 0 refit, 8 rebuilt in 0 ms; TLAS 8 instances in 0 ms
debug: device: commit cpu1: 38.4 KiB held, 4.52 KiB copied in 0 ms; 0 structures kept, 0 refit, 8 rebuilt in 0 ms; TLAS 8 instances in 0 ms
debug: device: render output/cornell_box/final/default/cornell_box.exr cpu0: 144 passes (56%) in 2.75 s
debug: device: render output/cornell_box/final/default/cornell_box.exr cpu1: 112 passes (44%) in 2.67 s
```

A **change set** is what a sync gives to the devices: what the scene added,
changed and removed. At `debug`, the component `device` also checks each one
against those before it, before any device commits it. A mistake in it stops
the render, with an internal error that names it. Each commit then logs what
the devices hold, with a digest: a number computed from all of it. Two
renders of the same stage give the same digest. So a different digest says
that two renders did not see the same scene:

```text
debug: device: change set check: change set 1: 7 prototypes (7 instances, 30 triangles, 0 emissive), 1 light, 3 materials, 1 camera, 0 textures added, 0 updated, 0 removed
debug: device: change set check: change set 1 is consistent; it holds 7 prototypes, 1 light, 3 materials, 1 camera, 0 textures (state d33c103d7089f303)
```

**The cluster.** At `debug`, the component `cluster` of the coordinator node
logs these events:

- each render node that joins, with its host, address and devices, and
  whether the coordinator node accepted it or why it refused it;
- each zone the coordinator node hands to a render node, with its image
  tiles and passes, the rate it chose the size from, T, and the passes left to
  hand out;
- each render node's commit, with the devices that have room for the frame,
  and those that do not and sit it out;
- each render node that leaves, with the passes it returned.

A device's log records each render of a product as a **batch**: the passes
of image tiles it rendered, counted as passes of the whole image, and their
time. At `trace`, each batch has a line after the device's line, with its
first pass, its number of passes and its time. After the line of each commit come lines for what it built,
refitted or rebuilt of each prim.

To report a problem, run umbra with `UMBRA_LOG=debug` and attach what it
prints.

### The CPU and memory under a phase

On a terminal, a line under the phase's line shows the CPU and the memory of
umbra's cgroup:

```text
Rendering output/cornell_box/final/default/cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.33 s
  cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
  disk ↓150.0 ↑30.0 MB/s, 18% blocked
```

- `N% busy`: how much of the CPUs that umbra may use ran, over the last
  second. In a container, a limit (`--cpus`) or a list of CPUs
  (`--cpuset-cpus`) may leave it fewer than the machine has. A CPU device
  uses all it gets, so a value near 100% is normal while umbra renders.
- `N% throttled`: how often the limit `--cpus` stopped umbra, over the last
  second. Linux grants the limit's CPU time in periods, most often of 100 ms.
  When umbra has spent the time of a period, Linux stops it until the next one.
  The figure is the share of the periods in which that happened. A period counts
  whole, even when umbra was stopped for a small part of it. The figure shows
  only when there is such a limit. Raise the limit to lower it.
- `N% pressure`: the share of the last second during which a thread was ready
  to run and had no CPU. Other programs on the same CPUs raise it.
- `ram N%`: the memory in use now, as a share of the container's limit
  (`--memory`), or of the machine's RAM without a limit. It leaves out the
  page cache, since Linux takes that back when a program needs the room. It
  counts the rest, which Linux can free only by moving it to the disk (swap)
  or by killing a process. umbra lists the sizes with its devices as it
  starts.
- `N% stalled`: the share of the last second during which a thread waited for
  memory. It rises when the memory is almost full. Linux then takes pages
  back, and must read them again soon after.

`throttled` and `pressure` point at different causes. When `throttled` is
high, the limit is too low. When `pressure` is high, the CPUs are shared with
others. Some versions of Linux count the time stopped by the limit in
`pressure` too. So when both are high, look at the limit first.

Linux gives `busy` and `throttled` in the cgroup's `cpu.stat`. `throttled` is
the growth of its `nr_throttled` over that of its `nr_periods`. Linux gives
`ram` in `memory.stat` (its `anon` and `shmem`), and `pressure` and `stalled`
on the `some` line of `cpu.pressure` and `memory.pressure`. A figure that the
system does not give is left out. Without cgroup v2, the whole line is. When
stderr is not a terminal, and with `-q`, it never shows.

### The GPUs under a phase

On a terminal, on a machine with GPU devices, a line under the CPU and
memory line shows the GPUs of the machine. It says whether something holds
them back, and whether another program uses them:

```text
Rendering output/cornell_box/final/default/cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.33 s
  cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
  gpu 88% busy, 9% throttled, 15% others · vram 80%
  disk ↓150.0 ↑30.0 MB/s, 18% blocked
```

The figures cover about the last second. The render node of the machine reads
them from NVML, a library of NVIDIA's driver (`libnvidia-ml.so.1`):

- `N% busy`: the share of the time that a program ran on the GPU. A GPU that
  renders stays near 100%, so a high value is normal.
- `N% throttled`: the share of the time that the GPU ran slower because it
  was too hot, or had reached its power limit. When both held it back, the
  larger of the two shares shows.
- `N% others`: the share of the GPU's time that programs other than umbra
  took, such as another render or a desktop.
- `vram N%`: the memory of the GPU in use, by every program. umbra lists the
  sizes with its devices as it starts.

With several GPUs, `busy`, `throttled` and `others` are the means over them,
and `vram` adds up the memory of all. To find one GPU in trouble, look at its
own line while a product renders (see [The render devices under a render
phase](#the-render-devices-under-a-render-phase)).

A figure that the driver does not give is left out. Without a GPU device, or
without NVML, the whole line is. `others` is also left out in a container
that has process numbers of its own: NVML names the processes by the numbers
they have outside, so umbra cannot find itself among them.

`throttled` and `others` say that something holds the GPUs back, and
[the bottleneck's mark](#the-bottlenecks-mark) marks them. `busy` and the
VRAM are never marked.

`umbra render` shows the GPUs of its own machine, and `umbra join` those of
its own. The figures are new every second. When stderr is not a terminal, and
with `-q`, the line never shows.

### The machine's IO under a phase

On a terminal, another line under a running phase's line shows the reads and
writes of the machine, its IO. It says whether the disk or the network holds
the phase back:

```text
Rendering output/cornell_box/final/default/cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.33 s
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, 60% blocked
```

The line has two parts. Each shows once it has moved bytes since the phase
began, or once umbra saw a thread wait for it:

- `disk`: the local disks of the machine, read and written
  (`/proc/diskstats`).
- `network`: the network file systems and umbra's own connections, summed.
  - NFS and SMB mounts count the bytes read from and written to their
    servers. Linux gives them in `/proc/self/mountstats` and
    `/proc/fs/cifs/Stats`.
  - Other network file systems count no bytes: Linux has no figure for them.
  - umbra's connections are those between the coordinator node and its
    render nodes, the one `umbra render` starts included.

A phase mostly uses one kind. The load of the stage and the writes of files
use the disks and the mounts. A render uses the connections to the render
nodes.

↓ is what comes in: read, or received. ↑ is what goes out: written, or sent.
Each is the rate over the last second, and is left out when it is zero.

`N% blocked` is the share of the last second spent waiting for the disk or
the network, 100% at most. Several waits may go on at once, so umbra does not
add them. It shows the largest of these:

- for `disk`:
  - the time that a process of umbra's cgroup waited for IO, which Linux
    gives in the cgroup's `io.pressure`;
  - the time that a thread of umbra waited on a virtiofs mount;
- for `network`:
  - the time that the NFS servers took for reads and writes. Many requests
    may go on at once, so a busy mount reaches 100%. SMB gives no such time;
  - the time that umbra waited to send, because the other machine, or the
    link to it, takes the bytes more slowly than umbra sends them;
  - the time that a thread of umbra waited on a FUSE network mount, such as
    `fuse.sshfs`.

Linux does not count the waits on virtiofs and FUSE mounts in full, so umbra
finds them by looking at its own threads many times per second. They are the
**sampled waits** (see [Sampled waits](#sampled-waits)). Linux does not count
the bytes of these mounts either. So a phase that waits on one may show no
bytes: `disk 0.0 B/s, 43% blocked`.

A terminal counts the sampled waits of these processes:

| Terminal | Sampled waits on its IO line |
| --- | --- |
| `umbra render` | its own process's: writing the products and the checkpoints. Those of the render node it starts: loading the stage and reading the textures. Those of any `umbra join` of the same machine in its run. |
| `umbra join` | its own process's: loading the stage and reading the textures. |

A render node counts while it joins the run and while it is in it. One on
another machine waits for that machine's disk, so its waits do not show here.

The figures are the machine's, not umbra's alone, except the sampled waits.
So a disk that another process keeps busy shows too. In a container, the
disks and the mounts are those the container sees. Each terminal shows its
own machine. The line changes every 100 ms, and goes when the phase ends.

A figure that the system does not give is left out, and never shows as 0.
Without `io.pressure`, `disk` has no `blocked`, unless umbra caught a sampled
wait. When stderr is not a terminal, and with `-q`, the line never shows.

### The render devices under a render phase

On a terminal, a phase that renders a product (`Rendering <file>`) shows a
line for each device of the run, below the machine's lines:

```text
Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.33 s
  cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
  gpu 88% busy, 9% throttled, 15% others · vram 80%
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, 60% blocked
  render-01 gpu1   3% waiting, vram 62%, throttled: thermal
  render-02 gpu0  48% waiting, vram 29%
```

Each line names the render node by its host name, then the device. When
two render nodes share a host name, each takes its number after it:
`render-01#3`. Then come the device's figures:

- `N% waiting`: the share of the last second that the device waited for
  passes to render. A device that waits lacks work: the coordinator node, the
  network or the other devices of the render node hold it back. The figure
  shows from the device's second report on. The wait of a guided frame's devices for the
  field of its learning phase does not count: they wait on purpose.
- `ram N%` or `vram N%`: the memory in use, by every process. For a CPU
  device, it is the RAM of its NUMA node, without the page cache. For a GPU
  device, it is the GPU's memory.
- `throttled: thermal` or `throttled: power`: the device runs slower than it
  could. `thermal` says that it is too hot. `power` says that a GPU reached
  its power limit, or that the machine's power brake slows it. For a CPU
  device, only `thermal` shows, and only on x86. Nothing shows while the
  device runs at full speed.

A figure that the system does not give is left out. Those of a GPU need NVML.

The lines are sorted by the name of the render node, with numbers in their
natural order (`render-2` before `render-10`). Within a render node, the CPU
devices come before the GPU devices. A line keeps its place while the run's
devices stay the same. At most 8 lines show. With more than 8 devices, the 7
that waited most show, in the same order, and a last line counts the rest:
`… 3 more devices, at most 2% waiting`.

`umbra render` shows the devices of every render node, those of other
machines included. `umbra join` shows its own. The figures are new every
second. When stderr is not a terminal, and with `-q`, the lines never show.

### The bottleneck's mark

On a terminal, a figure that holds the render back is drawn in reverse video:
the colors of its text and of its background are swapped. The eye then finds
it without reading every line. Here `[...]` stands for the reverse video:

```text
Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.33 s
  cpu 94% busy, 12% throttled, [31% pressure] · ram 68%, 3% stalled
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, [60% blocked]
  render-01 cpu1   3% waiting, ram 62%, [throttled: thermal]
```

- **Which figures.** Only the figures of waiting: `blocked`, `throttled`,
  `pressure`, `stalled`, the GPU line's `throttled` and `others`, a
  device's `waiting`, and `throttled: <reason>`. The CPU's and the GPUs'
  `busy`, a throughput, the memory used and the VRAM used are never
  marked, since a high value is normal for them.
- **When.** A share over the last second is marked once it reaches 25%, and
  unmarked once it falls below 15%. Between the two it keeps its mark, so
  the mark does not flicker at each redraw. `throttled: <reason>` is marked
  while it shows.
- **Each on its own.** Every figure over 25% is marked, with its own
  marking. Two resources may hold the render back at once.
- **Only the figure**, never the whole line, so the line still names the
  resource.

Reverse video reads on any theme of the terminal. The variable `NO_COLOR`,
which asks programs for no colors, does not turn it off. Like the lines it
marks, it shows only on a terminal, and never with `-q`.

## Reporting a render's figures

The log scrolls away, and a script cannot read it well. So every render also
writes the figures of each frame to a file: how long each step took, on which
device, and what the machine did meanwhile. The file is `stats.<frame>.json`,
in the run directory beside the frame's images. The number of the frame has 4
digits, and keeps its fraction: `stats.0001.json`, `stats.0012.5.json`. A
render of the default time writes `stats.json`. The file holds one JSON
object, on one line.

To read the figures yourself, use `umbra stats <scene>`, which joins the
files of all the runs of the scene (see
[Reading a run's figures](README.md#reading-a-runs-figures)). A script reads
the files:

```sh
umbra render scene.usda --render-settings=final --frames=1..24
jq '.render_seconds' output/scene/final/1-24/stats.*.json   # each frame's render time
jq -s 'map(.render_seconds) | add' output/scene/final/*/stats.*.json   # over every run
```

### The marks of `umbra stats`

On a terminal, `umbra stats` draws in reverse video the figures that say
something waited or went wrong. It is the mark of the live progress (see [The
bottleneck's mark](#the-bottlenecks-mark)). A figure is marked for one of
three reasons.

**It waited for a large part of its phase.** The wait took 25% of the phase or
more, and the phase took 1 s or more:

| Figure | Its phase |
| --- | --- |
| A device's `waiting` | The frame's render, `render_seconds`. The percentage on the line is of the render node's time on the frame, which also holds the sync and the commit, so it may be a little lower. |
| `blocked` of a `load IO` line | That load. |
| `blocked` of a `write IO` line | That product's write. |
| `blocked` of the `checkpoints` line | Writing those checkpoints. They took 1 s or more on average. |
| `memory stalled` and `throttled` of a render node's `system` line | The render node's time on the frame. `throttled` adds up the CPUs that the limit stopped, so it may reach 25% with each CPU stopped for less. |

**Something went wrong.** These are marked whenever they show: a lost render
node, a device that sat out and the bytes it held as it ran out of memory, the
passes returned, and a device's `throttled`,
the time that heat or a power cap slowed it down. A `device-throttled` hint
names that last one, which is marked already.

**A hint names it**, whatever its share (see [Hints at the end of a
run](#hints-at-the-end-of-a-run)):

| Rule | Figure marked |
| --- | --- |
| `load-io`, `write-io` | `blocked`, of the load or the write |
| `checkpoint-io` | `blocked`, of the checkpoints |
| `memory-limit` | the memory limits reached |
| `memory-stall` | `memory stalled` |
| `cpu-limit` | `throttled` |
| `network-buffer` | `film wait` |
| `film-interval` | `cost`, on the render node's `films` line |
| `too-few-passes` | `samples per pixel`, in a frame of one product, where they are the frame's passes |

Two render nodes on one host have the same name in a hint. umbra then compares
the figures of the hint with those of each render node, and marks the one that
has them. When both have them, or neither, it marks none. It finds the product
of a `write-io` hint in the same way.

The text does not show the figures of the other rules, such as `cpu-pressure`
and `retransmissions`. Nor does it show the coordinator node's own machine. A
hint about one of them marks nothing, and its text still ends the figures.

A value that is high and normal is never marked: the shares of the render and
the write, the memory in use, the uncounted memory, and the
throughputs.

**The time blocked** on these lines is the larger of `blocked_seconds` and the
two sampled times, `sampled_disk_blocked_seconds` and
`sampled_network_blocked_seconds` (see [Sampled waits](#sampled-waits)). A load
from a FUSE or virtiofs mount may have 0 s of the first and 4 s of the others.
The text then says `blocked 4.00 s`, with or without marks. No counter holds the
bytes of such a mount, so the line has no rate when it shows no bytes. `--json`
keeps the figures apart, and its totals sum `blocked_seconds` alone.

**Several frames** show the time blocked of all their loads, of all their writes
and of all their checkpoints. It is marked when it is 25% of their summed time
or more, and they took 1 s or more on average. Four writes of 0.4 s, each
blocked 0.15 s, have no mark. A hint of any of the frames marks it too.

**A comparison** marks `load blocked` and `write blocked` in the same way, over
every render node and product. It marks a device's `waiting` when one of the
devices of that name waited for 25% of the render or more. Each run's value has
its own mark: `waiting: [3.00 s] (was 200 ms, +1400%)`. The `*` of a comparison
means something else: the time of a phase changed. A device's `throttled` is
marked in each run that slowed it down.

The marks show only when stdout is a terminal. Through a pipe or into a file,
the text is the same without them. `NO_COLOR` does not turn them off.

### When the file is written

The coordinator node writes the report of a frame while the next frame
renders. It writes the file once both of these hold:

- the frame's products are written;
- every render node that rendered the frame has sent its figures of it, the
  one `umbra render` forks included.

A render node may be slow to send its figures, or never send them. So the
file is written at the latest once the next frame has rendered, or 5 seconds
after the last frame, with the figures there are.

The coordinator node writes the whole file as `stats.<frame>.json.tmp`, then
renames it. So a file with the final name is always complete, and a script can
read the finished frames while the render goes on. They stay when a render is
interrupted. A render killed while it writes one leaves at most the `.tmp`
file. umbra does not wait for the disk to have a stats file, so a power cut
soon after a frame may spoil or lose the file of that frame. A resumed render
does not need it, but `umbra stats` refuses an empty one: remove it then. When
a file cannot be written, umbra says so on stderr, and the render goes on. No
file holds the totals of a run: add up those of its frames.

### The fields of the file

Each file says which run it measured, in `run`: umbra's version, commit and
build type, the scene and the render settings. `build_type` is `Release` for a
released umbra. A `Debug` build renders many times slower, so its times say
nothing of a release's. `render_nodes` holds the figures that each render node
sent, one entry per render node. Those of the load of the stage come with the
first frame that the render node rendered. Here is one file, on several lines
and without some of its fields:

```json
{"schema": 1,
 "run": {"umbra": "0.1.0", "commit": "0fcdbdb02ceb", "build_type": "Release",
         "scene": "shot.usda", "settings": "/Render/final"},
 "frame": 1001, "seconds": 31.2, "end_seconds": 40.6, "render_seconds": 30.1,
 "peak_rss_bytes": 1073741824,
 "system": {"major_faults": 0, "memory_stalled_seconds": 0,
            "memory_limit_bytes": null, "memory_limit_reached": 0,
            "cpu_limit": null, "throttled_seconds": 0,
            "quota_periods": 0, "throttled_periods": 0, "cpus": 32,
            "cpu_pressure_seconds": 0.21, "cpu_usage_seconds": 41.3},
 "products": [{"file": "output/shot/final/1001-1100/beauty.1001.exr", "pixels": 2073600,
               "lit_pixels": 1988412,
               "render": {"samples_per_pixel": 512, "films": 61},
               "write": {"seconds": 0.096, "bytes": 33182510, "vars": 4, "channels": 11,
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
    "film_wait_seconds": 0.02,
    "system": {"major_faults": 12, "memory_stalled_seconds": 0,
               "memory_limit_bytes": null, "memory_limit_reached": 0,
               "cpu_limit": null, "throttled_seconds": 0,
               "quota_periods": 0, "throttled_periods": 0, "cpus": 32,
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
| `run.build_type` | The build type of umbra, such as `Debug` or `Release`. A Debug build renders many times slower. A file that an older umbra wrote lacks it. |
| `run.scene` | The scene, as given on the command line. |
| `run.settings` | The path of the RenderSettings prim the render used. |
| `frame` | The frame's time code. It is null for the default time of a stage without time codes. |
| `seconds` | The frame's whole time on the coordinator node, from its announcement to the end of its last write. |
| `end_seconds` | When the frame ended, at the end of its last write, in seconds from the start of the run. The difference between two frames' values is the wall time between their ends. |
| `render_seconds` | The frame's render, from the first commit of the frame that the coordinator node receives, from any render node, to its last partial film folded. The wait for a render node to join, its start, the stage's load and the frame's sync come before the commit, and count in `seconds` alone. It leaves out the learning phase, so the passes per second of a guided frame compare with those of an unguided one. It is 0 when no render node commits the frame. |
| `guiding` | How the frame was guided (see [Path guiding](README.md#path-guiding)). |
| `guiding.guided` | Whether the frame rendered with a guiding field. |
| `guiding.off_reason` | Why it did not, or null: `umbra:pathGuiding is off`, `the learning phase found no light`, or `the run stopped during the learning phase`. |
| `guiding.seconds` | The learning phase: from the own render node's commit of the frame until the field went to every render node. The render's time, `render_seconds`, starts after it. The figures below are null for a frame with no learning phase. |
| `guiding.trace_seconds`, `guiding.train_seconds`, `guiding.send_seconds` | Of `guiding.seconds`, the time that the own render node traced the small images, the time that the coordinator node trained the field, and the time it took to send the field to every render node, each over every round. The rest is the time that messages took between them. |
| `guiding.render_node` | The number of the render node that traced: the coordinator node's own. |
| `guiding.cameras`, `guiding.rounds`, `guiding.passes` | The cameras traced through, the rounds, and the passes of the small images over every round and camera. |
| `guiding.images` | The width and the height in pixels of each camera's small image, the pixels it traced: `[[960, 402]]`. `umbra stats` shows the passes alone when it is absent. |
| `guiding.samples` | The light samples the field trained on, over every round. |
| `guiding.regions`, `guiding.field_bytes` | The regions of the field, and its size. |
| `guiding.sent_to` | The render nodes the field went to as the phase ended. One that joined later got it too, and is not counted. |
| `peak_rss_bytes` | The peak memory the coordinator node held since it started, at the frame's end. |
| `system` | The coordinator node's machine over the frame, from the frame's announcement to its report. It holds the figures of `render_nodes[].system`, below. |
| `products` | The frame's render products, in the render settings' order. |
| `products[].file` | The product's file. |
| `products[].pixels` | The pixels of the product's data window. The product renders every one of them. |
| `products[].lit_pixels` | The pixels of the product's `color` whose red, green or blue is not 0, counted when the coordinator node writes the frame. 0 when the image is black, and `umbra stats` names such a frame (see [Reading a run's figures](README.md#reading-a-runs-figures)). Null or absent when the product has no count, as a product with no `color`. `umbra denoise` leaves it as it is. |
| `products[].render.samples_per_pixel` | The samples rendered for each pixel. |
| `products[].render.films` | The partial films folded into the product film. |
| `products[].write.seconds` | The time of writing the product's file, until the disk has it. Each product writes one file. |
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
| `checkpoints` | Each checkpoint the coordinator node wrote since the report of the frame before, in the order it wrote them. These are the periodic ones: the one written when a run suspends or fails comes after the last report. The first checkpoint of a frame may come early, before the frame has a pass: umbra writes it so that it can delete that of the frame before. It is empty when it wrote none. Each gives its `seconds` and the `bytes` of its file on disk. It then gives its `blocked_seconds`, `major_faults`, `read_bytes`, `written_bytes`, `network_read_bytes`, `network_written_bytes`, `sampled_disk_blocked_seconds` and `sampled_network_blocked_seconds`, as `products[].write` gives them. The `checkpoint-io` hint reads them. |
| `render_nodes` | Each render node that took part in the frame, in the order they joined. |
| `render_nodes[].number`, `host` | The render node's number in the run, and its host's name. |
| `render_nodes[].passes`, `films` | The passes the coordinator node folded from the render node's partial films of the frame, and the count of those films. |
| `render_nodes[].received_bytes` | The bytes the coordinator node received from the render node over the frame, mostly its partial films. |
| `render_nodes[].rate` | The render node's passes per second, as its partial films measured it. It is null before one measured it. |
| `render_nodes[].passes_returned` | The passes the render node held that returned to be rendered again: as it went, or as a GPU of it failed and sat out. |
| `render_nodes[].film_interval_seconds` | The render node's target film interval: how often the coordinator node asked it for a partial film, not how often one came. The coordinator node chooses the interval again as the frame goes, and each zone it hands out carries it. The value is the mean over the zones the render node was handed: with three zones at 1 s and one at 5 s, it is (1 + 1 + 1 + 5) / 4 = 2 s, however long each zone took. It is null when it was handed none. How often a film came is `render_seconds` over the render node's `films`, which `umbra stats` shows after `every`. The two differ. A film goes early when a device runs out of passes, and the many short zones at the start of a run pull the mean down. |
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
| `render_nodes[].compile_seconds` | The time the render node's GPUs took to compile their programs, before its first frame. Its devices' times add up, since they compile one after another. It comes only with the first frame the render node rendered, and only when a device compiled: none does when OptiX's disk cache holds the programs. The time is in no frame's: the render node joins once it has compiled. |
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
| `render_nodes[].devices` | Each device of the render node. The rows below give its fields. |
| `render_nodes[].devices[].name`, `kind` | The device's name, such as `gpu0`, and whether it is a `cpu` or a `gpu`. |
| `render_nodes[].devices[].fit` | `fits` when the device had room for the frame, and `sat_out` when it sat the frame out. |
| `render_nodes[].devices[].passes` | The passes the device rendered. |
| `render_nodes[].devices[].dropped_samples` | The samples the device dropped, because one of their numbers was not a number (NaN) or was infinite. A fault in a shader or in the scene causes that. umbra drops such a sample whole, since it would spoil its pixel. The pixel keeps the mean of its other samples. A frame that dropped any logs a warning with their total and the device that dropped the most: `Frame 1001: 37 samples dropped as NaN or infinite (most on render node 2 (render-02) cpu1)`. |
| `render_nodes[].devices[].rays` | The rays the device traced, summed over its products, by kind. `camera` counts the rays from the camera, one per sample. `bounce` counts those that go on after a path of light meets a surface. `shadow` counts those that look whether a light reaches a surface. More rays per sample mean longer paths. More rays per second mean a faster device. It is null when the device rendered no product. |
| `render_nodes[].devices[].products` | The device's render of each product, in their order: its `passes`, the `batches` it took them in, `batch_seconds`, the mean time of one batch (null without any), its `seconds`, its `waiting_seconds` of those, and its `rays`. |
| `render_nodes[].devices[].waiting_seconds` | The time the device had no pass to render while the frame rendered. It waits for more passes, or for a product to end. Once it has left the last product of the frame, it waits until the frame ends. The sync, the commit and a frame the device sat out do not count. |
| `render_nodes[].devices[].throttled_seconds` | The time over the frame during which the device ran slower than it could, because of heat or power. It is null when the device cannot tell. |
| `render_nodes[].devices[].throttle_reason` | What slowed the device longest, `thermal` or `power`. It is null when nothing did. |
| `render_nodes[].devices[].commit` | The device's commit: its `name` and the `seconds` it took, then the parts of that time below. |
| `render_nodes[].devices[].commit.held_bytes` | The bytes the device's own allocations hold after the commit: its render data and its image. They include what Embree or CUDA allocate for the device. For a device that sat out, they are the bytes it held as it ran out of memory, before it dropped them, and `umbra stats` marks them. |
| `render_nodes[].devices[].commit.held_by_kind` | Those bytes by kind, which sum to `held_bytes`. The first seven are the kinds of `sync.host_copies`, as the device holds them: `points_bytes`, `indices_bytes`, `primvars_bytes`, `instances_bytes`, `materials_bytes`, `lights_bytes` and `cameras_bytes`. Then come `textures_bytes` and `structures_bytes`, the acceleration structures and their scratch memory. `films_bytes` holds the film's planes, the sampler's cache and the spectral tables. `paths_bytes` holds the paths in flight, their queues and what launches them. `guiding_bytes` holds the frame's guiding field, from its arrival until the next commit. A device allocates its film and paths at its first render, so they count from the second frame's commit on. |
| `render_nodes[].devices[].commit.copied_bytes` | The bytes the commit copied or uploaded into the device's memory. They are almost none for a scene that did not change. |
| `render_nodes[].devices[].commit.copy_seconds` | The time of the rest of the commit: the copies or uploads, and the waits for them. |
| `render_nodes[].devices[].commit.structures_kept` | The acceleration structures of meshes and lights the device kept as they were. |
| `render_nodes[].devices[].commit.structures_refit` | The structures the device refitted to points that moved. |
| `render_nodes[].devices[].commit.structures_rebuilt` | The structures the device built anew, for the first time or again. |
| `render_nodes[].devices[].commit.structures_seconds` | The time of the refits and builds. |
| `render_nodes[].devices[].commit.tlas_instances` | The instances of the TLAS. The device rebuilds the TLAS at every commit. |
| `render_nodes[].devices[].commit.tlas_seconds` | The time of that rebuild. |
| `render_nodes[].film_wait_seconds` | The film wait, summed over the render node's devices. A device waited for passes with none at hand, while a partial film of theirs went out. That send may have held the frame open. The `network-buffer` hint reads it. |
| `render_nodes[].system` | The render node's machine over the frame, as the hints read it. A figure is null where umbra cannot read it. `major_faults` counts umbra's page faults that read their page from the disk. `memory_limit_bytes` is the cgroup's memory limit, null without one, and `memory_limit_reached` the times the cgroup reached it. `cpu_limit` is the cgroup's CPU limit, in CPUs, null without one. `quota_periods` counts the periods of that limit that passed, and `throttled_periods` those in which the limit stopped the cgroup. Both are 0 without a limit. `throttled_seconds` is the time that the limit stopped the cgroup, as Linux gives it: added up over the CPUs. With several CPUs stopped at once, it may be longer than the frame. `cpus` counts the CPUs umbra may run on. `memory_stalled_seconds` and `cpu_pressure_seconds` are the `some` totals of the cgroup's `memory.pressure` and `cpu.pressure` over the frame: the time a task waited for memory, and the time a task was ready to run and had no CPU. `cpu_usage_seconds` is the CPU time the cgroup's threads ran, from its `cpu.stat`, on every CPU. See below. |
| `render_nodes[].scene_file_system` | The type of the mount the scene's file is on, as the render node sees it: `nfs`, `smb`, `fuse.sshfs`, `virtiofs`. It is null on a local disk. See [File systems](#file-systems) below. |
| `render_nodes[].scene_file_system_kind` | The kind of that mount: `network` or `other`. It is null on a local disk. |
| `hints` | The hints the frame fired (see [Hints at the end of a run](#hints-at-the-end-of-a-run)). Each hint gives its `rule`, the `figures` it read, by name, and its `finding` and `remedy`, as the log writes them. A hint about one render node names it in `render_node`, by its host's name. A hint about one device names it in `device` too. `hints` is absent when the frame fired none. |

**Was the disk slow?** Compare `blocked_seconds` with the `seconds` of the
same load or write. When it is a large share, and `read_bytes` or
`major_faults` are high, the disk is slow, or a limit slows it. When it is
near zero, the files were in the page cache already, and the time went to
umbra's own work.

`blocked_seconds` is the time during which at least one task of umbra's
cgroup waited for IO. Linux gives it in the cgroup's `io.pressure`. In a
container, the time is umbra's. Outside one, the other programs of your login
session count too. It is null without cgroup v2, or when Linux does not
measure such waits (pressure stall information). The faults and the bytes read
and written are umbra's own, wherever it runs.

**Was the network slow?** `read_bytes` and `written_bytes` count only what
reaches a local disk. A stage loaded from NFS waits on the network. So its
`blocked_seconds` grows, and its `read_bytes` stays near 0.
`network_read_bytes` and `network_written_bytes` give the bytes of the
network mounts instead:

- For NFS, umbra reads `/proc/self/mountstats`. It sums the bytes read from
  and written to the server, from the `bytes:` line of each `nfs` and
  `nfs4` mount. Reads the page cache served do not count.
- For SMB, umbra reads `/proc/fs/cifs/Stats`, when the kernel has the
  `cifs` module. It sums the `Bytes read` and `Bytes written` of each
  share.

Linux counts these bytes per mount, not per process. So they are the whole
machine's: another process that reads the same mount at the same time counts
too. umbra sums every NFS and SMB mount it sees, not only the scene's. In a
container, it sees the container's NFS mounts and every SMB share of the
machine. It leaves out SMB 1, whose shares give no such line. A mount that
goes away during the phase counts 0. Linux has no such count for any other
file system, such as FUSE or virtiofs. On a machine with no NFS or SMB mount,
both figures are `null`.

**Was the machine busy?** `cpu_pressure_seconds`, `memory_stalled_seconds` and
`cpu_usage_seconds` are those of umbra's cgroup, as `blocked_seconds` is. The
live progress shows the same figures (see [The CPU and memory under a
phase](#the-cpu-and-memory-under-a-phase)).

**Was a device slowed down?** Each render node tells the coordinator node
every second whether each device is slowed down. When it is, the second
counts in the device's `throttled_seconds`. A device that cannot tell, such
as a CPU device on Arm or a GPU without NVML, gives null.

### File systems

What a slow read or write means depends on where the file is. So umbra tells
three kinds of file system apart, by the type of the mount that holds the
file. It finds the mount and its type in `/proc/self/mountinfo`: the mount
point that is the longest start of the file's real path. A file that does not
exist yet, such as a product before its write, is on its directory's mount.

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

On a FUSE or virtiofs mount, `blocked_seconds` is too low. Linux counts a wait
there only when a program reads a file in order, and Linux reads ahead of it.
It does not count a direct read, a random read, a write, or an open. The
sampled waits count those reads and writes.

### Sampled waits

Linux does not count every wait on a FUSE or virtiofs mount. So umbra finds
them itself. In each process of umbra, a thread named `wait sampler` looks at
every other thread, many times per second. It reads what the thread does in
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

A look that catches a wait counts the time until the next look, once, however
many threads wait. So a sampled time is the time during which at least one
thread waited, as `blocked_seconds` is, and you can compare the two. Do not
add them up: they may count the same wait.

| While | A look every |
| --- | --- |
| umbra loads the stage, writes a product or writes a checkpoint | 10 ms |
| a render node's devices render | 100 ms |

A wait shorter than the time between two looks may be missed. Over many such
waits, the figure is about right: a wait of half that time is caught half
the times. On a busy machine, the thread runs late and looks less often, so
the figure is too low. umbra looks with or without a terminal, and with `-q`.

The samples miss three waits:

- A page fault. A program may map a file into its memory and read it there,
  without a call to Linux. OpenUSD does so with `.usdc` layers. Their load
  shows in `major_faults` and in `blocked_seconds` alone.
- A call that names a file by its path, such as an open or a `stat`.
- A thread of a process that is not umbra's. Each process of umbra looks at
  its own threads. A render node sends its sampled times to its coordinator
  node, whose IO line shows those of its own machine (see [The machine's IO
  under a phase](#the-machines-io-under-a-phase)). Those of a render node's
  load also reach the stats file and the `load-io` hint.

Where Linux hides from a process what its threads do, as under some security
profiles, the sampled figures are null.

### The version of the fields

`schema` is 1 while umbra's version is 0.X.Y. A release of 0.X.Y may add,
rename or remove a field, or change what it holds, and `schema` stays 1. So a
script reads the files of the release it was written for. From 1.0, `schema`
stays when a release adds a field, and grows with any other change.

### The figures of the movies

`umbra encode` writes the figures of the movies it made into
`stats.encode.json`, in the settings' directory, beside the movies. Only
`umbra encode` writes it. The file holds one JSON object, on one line: its
`schema`, 1 as for the stats files of the frames, and `movies`, one entry per
movie under the movie's name. A movie in a subdirectory of the settings'
directory is named by its path from there, such as
`color/shot010-beauty.mp4`. Here is one file, on several lines:

```json
{"schema": 1,
 "movies": {"shot010-beauty.mp4": {
   "product": "/Render/beauty", "layer": "umbraDenoise",
   "frames": 48, "first_frame": 1, "last_frame": 48, "unfinished_frames": 0,
   "frame_rate": {"numerator": 24, "denominator": 1},
   "width": 1920, "height": 1080, "bytes": 22439012,
   "max_cll_nits": 912, "max_fall_nits": 31,
   "seconds": 72.4, "encoded_at": "2026-12-27T15:42:10Z"}}}
```

| Field | Meaning |
| --- | --- |
| `product` | The render product of the movie, as messages name it: its prim's path, or `the implicit product`. |
| `layer` | The layer of the frames that the movie shows. |
| `frames` | How many frames the movie shows, one picture each. |
| `first_frame`, `last_frame` | The time codes of the first and the last frame: an integer when the time code is whole, and else a number. |
| `unfinished_frames` | How many of the frames are not finished: their run directory holds their checkpoint. |
| `frame_rate` | The movie's pictures per second, as an exact fraction: `{"numerator": 24000, "denominator": 1001}` for NTSC. |
| `width`, `height` | The size of the movie's picture, in pixels. |
| `bytes` | The size of the movie's file. |
| `max_cll_nits`, `max_fall_nits` | MaxCLL and MaxFALL, in cd/m²: the brightest pixel of the movie, and the brightest average of one picture. |
| `seconds` | The time that the two passes, the measure and the encode, took together. |
| `encoded_at` | The date and the time that the movie was finished, in UTC, as ISO 8601 writes them. |

Each `umbra encode` writes the whole file, with the movies it wrote, and
nothing of the file before it. When a movie fails, or a signal stops it, the
file holds the movies before it. A command refused or stopped before it
encodes anything, and a dry run, leave the file as it was. The file is written under a temporary name that holds the number of the
process, `stats.encode.json.<pid>.tmp`, then renamed, so a script reads all of
it or none. Of two encodes at once, the file of the last to end stays.

`umbra stats` shows the movies after the frames, and its `--json` holds them
as `encode` (see [Reading a run's figures](README.md#reading-a-runs-figures)).
A script reads the file as well:

```sh
jq '.movies[] | .bytes' output/shot010/final/stats.encode.json
```

### The figures of the denoise

`umbra denoise` writes the figures of the frames it denoised into
`stats.denoise.json`, in the settings' directory, beside the run directories
and the movies. Only `umbra denoise` writes it. The file holds one JSON object,
on one line: its `schema`, 1 as for the stats files of the frames, and
`frames`, one entry per product and frame, in the order of the products' names
and of their frames, the frame of the default time first. Here is one file, on
several lines:

```json
{"schema": 1,
 "frames": [
   {"product": "/Render/beauty", "frame": 1, "device": "cpu",
    "seconds": 2.41, "unfinished": false},
   {"product": "/Render/beauty", "frame": 2, "device": "cpu",
    "seconds": 2.38, "unfinished": true}]}
```

| Field | Meaning |
| --- | --- |
| `product` | The render product of the frame, as messages name it: its prim's path, or `the implicit product`. |
| `frame` | The frame's time code: an integer when it is whole, and else a number. `null` for the frame of the default time. |
| `device` | The kind of device that denoised the frame: `cpu` or `gpu`. |
| `seconds` | The time of the frame's denoise: the read of its file, the denoise itself and the write of its layer. |
| `unfinished` | Whether the frame was not finished when it was denoised: its run directory held its checkpoint. |

Each `umbra denoise` joins its frames into the file. When it ends, it reads the
file, replaces the entries of the frames it denoised, and keeps the others. A
frame that it takes and that has no `umbraDenoise` layer loses its entry: its
file changed during its denoise, as when a render finished the frame and wrote
it again, or the file was gone. A frame that it skips, because it has the layer
already, keeps its entry. A command that fails midway, or that refuses its
frames, leaves the file as it was.

The file is written under a temporary name that holds the number of the
process, `stats.denoise.json.<pid>.tmp`, then renamed, so a script reads all of
it or none. Before the rename, the command checks that the file still holds
what it read. If another command wrote it in the meantime, it reads and joins
again. There is no lock file. The check is not atomic, so two commands that end
at the same instant may lose the entries of one. Figures are lost then, never
images: the `umbraDenoise` layer of each frame's file says which frames are
denoised.

`umbra stats` shows the denoise after the frames, and its `--json` holds the
entries as `denoise` (see [Reading a run's
figures](README.md#reading-a-runs-figures)). It reads the file alone, and opens
no frame's file to confirm an entry. A script reads the file as well:

```sh
jq '[.frames[] | .seconds] | add' output/shot010/final/stats.denoise.json
```

## Hints at the end of a run

A render may be slow for a reason that you can remove: a container with too
little memory, a slow disk, too many devices for its passes. The figures show
it, but you would have to know where to look. So umbra looks for you, and ends
the render with hints. Each hint says what held the render back, the figures
that show it, and what to do. A hint is about one of these:

- a machine: the coordinator node's own, or that of a render node;
- the checkpoints that the coordinator node wrote (`checkpoint-io`);
- one device of a render node (`device-throttled`);
- the GPU programs that a render node compiled (`gpu-compile`);
- the connection to a render node (`network-buffer`, `retransmissions` and
  `film-interval`);
- the whole frame (`too-few-passes`);
- the choice of devices (`idle-gpu`).

A hint names the render node it is about, and the device.

The hints come after the cluster map. Each appears once, however many frames
have it. Each starts with `hint:`, and what to do is indented under it:

```text
hint: the container's CPU limit, 4 CPUs, stopped umbra in 120 of the frame's 400 quota periods (30%); its threads may run on 32 CPUs.
      Give the container the CPUs umbra runs on:
      podman run --cpus=32 ...
```

umbra gives a hint only when the figures point at one cause. Most rules need
two that agree. For example, a phase may be blocked on IO because of another
program. So `load-io` also asks that umbra itself read from the disk, or that
the file be on a mount. Most rules ignore a phase shorter than a second,
whose figures say little. `memory-limit`, `retransmissions` and
`film-interval` have no such limit.

On a healthy machine, a render ends with no hint. The table lists the rules by
the names that the stats file gives them. "Pressure" is the time that a task
waited for want of CPU or memory (see [The CPU and memory under a
phase](#the-cpu-and-memory-under-a-phase)):

| Rule | Fires when | Remedy |
| --- | --- | --- |
| `memory-limit` | The frame took 1,000 major page faults or more while umbra's cgroup reached its memory limit. | A memory limit for the container of 1.5 times the larger of the peak RSS and the limit, in GiB: `podman run --memory=24g`. |
| `memory-stall` | The memory pressure (`memory_stalled_seconds`) was 10% of the frame or more, and the frame took 1,000 major page faults or more. The cgroup did not reach a memory limit, so the machine, not the container, is short of memory. | The processes that hold the memory: `ps -eo rss,comm --sort=-rss`. Whether the machine swaps, the columns `si` and `so`: `vmstat 1`. |
| `cpu-limit` | The cgroup's CPU limit, below the CPUs umbra may run on, stopped umbra in 10% or more of that limit's periods (`throttled_periods` over `quota_periods`). | A CPU limit of the CPUs umbra may run on: `podman run --cpus=32`. |
| `cpu-pressure` | The CPU pressure (`cpu_pressure_seconds`) was 10% of the frame or more, while the cgroup used under 90% of the CPUs it may use: the lesser of its CPU limit and the CPUs it may run on. `cpu-limit` does not fire. Other processes took the CPUs umbra waited for. When umbra keeps every CPU busy, its own threads explain the pressure, and the rule stays quiet. | The processes that take the CPUs: `top -o %CPU`. Or umbra alone on the machine. |
| `load-io` | Loading the stage was blocked on IO half its time or more. The time blocked is the larger of `blocked_seconds` and the sampled time of the resource the file is on: `sampled_disk_blocked_seconds` on virtiofs, `sampled_network_blocked_seconds` on a FUSE network mount (see [Sampled waits](#sampled-waits)). Meanwhile umbra read from the disk or took a major page fault, or the stage's file is on a network mount or an other mount (see [File systems](#file-systems)). The finding names the mount: `its file is on a network mount (nfs)`, `its file is on a virtiofs mount`. | On a network mount: a copy of the scene on a local disk, or the commands that measure the mount's throughput (`dd`) and the link's speed (`ethtool`). On an other mount: a copy of the scene on a local disk, or `dd`. On a disk: `iostat -x 1`, whose `r_await` is the disk's latency. |
| `write-io` | Writing a product was blocked on IO half its time or more, under the same conditions as `load-io`, with umbra writing. | As `load-io`, for the file written. On a network mount: a local disk for the run, or `dd` and `ethtool`. On an other mount: a local disk for the run, or `dd`. On a disk: `w_await`. |
| `checkpoint-io` | Writing a checkpoint was blocked on IO half its time or more, under the same conditions as `write-io`, its other mount included. A frame fires it once, for the first of its checkpoints that does. | As `write-io`: a run directory on a local disk. On a network mount, `dd` and `ethtool`. On an other mount, `dd`. On a disk, `iostat -x 1`'s `w_await`. |
| `device-throttled` | A device's clocks were slowed down 10% of its render time or more, as its render node's heartbeats said. The hint names the device, its render node and the reason that slowed it down longest: `thermal`, too hot, or `power`, at its power cap or under a power brake. | `thermal`: the machine's cooling, `sensors` or `nvidia-smi -q -d TEMPERATURE`. `power`: the GPU's power limit, `nvidia-smi -q -d POWER`, raised with `nvidia-smi -pl` up to its maximum. |
| `gpu-compile` | A render node's GPUs compiled their programs before its first frame, since OptiX's disk cache did not hold them. The figure is `compile_seconds`. The rule fires however short the compile, since the remedy saves all of it. | OptiX's cache kept between runs: the directory that `OPTIX_CACHE_PATH` names, which a container must mount from the host. |
| `idle-gpu` | The run rendered on CPUs, and left a GPU of the coordinator node's machine idle that umbra can use. The figure is the number of `idle_gpus`, and the finding names them. The rule looks at no time, and does not say which kind of device is faster. It stays quiet with `--devices=none,cpu`, which does not look at the machine. | A new run on the GPUs: `--devices=all,gpu`. A run that was suspended goes on only on the CPUs. |
| `network-buffer` | A render node's devices waited for passes, with none at hand, 10% of their render time or more, while a partial film of theirs was still being sent. Meanwhile the render node's kernel or the coordinator node's caps the connection's buffer below the size umbra wants for it. | The kernel's limits raised to that size, on the coordinator node's machine and the render node's: `sysctl -w net.core.rmem_max=6250000 net.core.wmem_max=6250000`. |
| `retransmissions` | 1% or more of the TCP segments sent to a render node in the frame, and 100 or more, were sent again. | The commands that find the link's errors: `ethtool -S`, `ip link show` and `tracepath` to the render node. |
| `film-interval` | Keeping a render node's partial films within a tenth of the coordinator node's time needed a film interval beyond a minute. The coordinator node held the interval at a minute, so the partial films took more of its time. The figures are the mean `film_seconds` of a partial film, and `fold_seconds`, its part spent folding. The rest went to receiving. The figures also give `film_interval_wanted_seconds` and the `render_nodes` the interval was chosen among. The hint says whether receiving or folding took most of a partial film's time. | For a render of several frames, a render farm: the frames split across machines or smaller clusters, each rendering its own with `--frames=A..B`. For a render of one frame, fewer render nodes joined to `--cluster`: as many as keep the partial films within a tenth of the coordinator node's time. |
| `too-few-passes` | The frame had fewer passes than devices it fit, and its render took a second or more. A frame's passes are its products' samples per pixel, summed. Some devices had nothing to render. The figures are the `passes`, the `devices` and the `idle_devices`. | Fewer render nodes joined to `--cluster`: as many as suffice, those with the most devices first, from the devices they announced. Or the frames spread over machines, with `--frames=A..B` on each. |

A hint gives a value to set only when the value follows from what umbra
measured. umbra cannot measure everything, such as how fast a disk could be.
There, the hint gives the commands that measure it. umbra never changes the
system, and never runs the commands it suggests. The stats file of each frame
also holds the hints of that frame, under `hints`.

## The memory a frame takes

`umbra check` ends with hints too, when a frame may not fit a device (see
[Checking that a frame fits the devices](README.md#checking-that-a-frame-fits-the-devices)).
They have the form of a run's hints: what the check measures, what explains
it, and what to change. A rule reads a group of devices whose frame may take more
than their memory, and stays quiet when the change it would suggest saves
less than the bytes too many. Each hint appears once, however many groups
have it.

```text
hint: /World/Trees/Oak takes 9.1 GiB of the 20.4 GiB that frame 1001 takes on gpu0, in 61210112 triangles diced at 1 px.
      Set umbra:dicingRate to 1.4 on the RenderSettings prim. Its triangles fall to about 51%, and the frame fits 16 GiB.
```

| Rule | Fires when | Remedy |
| --- | --- | --- |
| `dicing-rate` | A mesh that the sync diced takes a quarter of the frame's most or more, and a dicing rate at most four times the one in use would save the bytes too many. A rate twice as large leaves a quarter of the triangles. The figures are the `mesh_bytes`, the `frame_bytes`, the `capacity_bytes`, the `triangles`, the `dicing_rate` and the `coarser_rate`. | The coarser rate, rounded up to a tenth of a pixel, as `umbra:dicingRate` on the RenderSettings prim. The rate is one setting for every diced mesh, so the others save bytes too. |
| `texture-size` | A texture takes a tenth of the frame's most or more, has four texels or more across for each pixel across that its prims cover, and a texture as large as those pixels would save the bytes too many. The figures are the `texture_bytes`, the `frame_bytes`, the `capacity_bytes`, the `texels` and the `covered_pixels`. | A texture of the power of two at or above the pixels it covers, which shows the same. |

A device's estimate of a texture is its name alone, with no texels. So
`umbra check` gives `texture-size` no texture to read, and the rule stays
quiet.

## When umbra crashes

A crash is umbra's fault, and its developers need to know where it happened.
So when Linux ends umbra for a fault in its code, umbra first writes a report
on stderr, and only there. The signals of such a fault are SIGSEGV, SIGILL,
SIGBUS, SIGFPE and SIGABRT. Copy the whole report into a bug report:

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
3. Then comes the stack: the function that was running, the one that called
   it, and so on. Each line, a frame of the stack, gives the file that holds
   the code, the place in it, and the function:
   `umbra::render::backend::pixel::SamplePixelFilter()+0x3e`.
4. Last come the files that the stack names, each with its build ID, a number
   that tells its build from others. With it and the places, umbra's
   developers find the line of the source.

Function names leave out their parameters and template arguments (`<>`). A
library may keep no names of its functions. Its line then has none, or that of
the nearest function that the library shows to others. Some code does not say
who called it, such as part of the denoiser's. The stack ends there, as above.

After the report, umbra dies of the signal as it would without the report.
The shell says so (`Illegal instruction (core dumped)`). The exit status is
128 plus the number of the signal. Run the same command again to resume the
render from its last checkpoint (see [Resuming a
render](README.md#resuming-a-render)).

The render node that `umbra render` starts reports its own crash. On a
terminal, the coordinator node shows that report above the progress lines. It
then says that it lost the render node.

## Where umbra is working

A render may seem stuck, or slower than it should be. Send it the signal
SIGUSR1 to see what it is doing. umbra writes on stderr where each of its
threads is, and goes on as if nothing had happened. It is also how to see where
a render node hangs, when the coordinator node warns that it `is still opening
the stage` (see [Clusters](README.md#clusters)):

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
number of the process and the time, in UTC. Then comes each thread, with its
number and its name. The name says what the thread does: `accept`,
`progress`, `tbb-worker-3`. `top -H` shows the same names. Under it is the
thread's stack, as in a crash report. A thread that does not answer within
three seconds shows `no answer`.

A report shows one moment. Send SIGUSR1 again a little later: a thread that
is stuck shows the same stack.

In the terminal, Ctrl-\ (SIGQUIT) writes the same report, then ends umbra.
The shell's exit status is 131. Use it on an umbra that no longer answers
Ctrl-C, and copy the report into a bug report: it says where umbra hung.

`umbra render` is two processes, and each reports its own threads. The
first line of a report names its process:

- SIGUSR1 reaches the process it is sent to. `pkill -USR1 -x umbra` reaches
  both. On a terminal, the report of the render node shows above the
  progress lines, as its other lines do.
- Ctrl-\ reaches both. The coordinator node writes its report and dies.
  Its render node writes its own on the terminal itself, since no one is
  left to show it. It first waits for the coordinator node to end, five
  seconds at most, so the two reports follow each other.
