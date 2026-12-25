# The progress shows the machine's IO, to find a bottleneck as it happens

Revised by docs/adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md.
The pressure stall information misses a wait on a FUSE or virtiofs mount. A
thread of each process samples those waits. The IO line's `blocked` and the
IO hints read the larger of the two.

Revised by #1078: the render node that `umbra render` forks no longer
writes on the terminal while the lines show. Its stderr is a pipe that the
coordinator relays above the progress lines
(docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). The
consequence below about a process that shares the terminal holds for other
processes only.

Revised by #1211: a CPU device's `ram N%` is no longer its node's
`MemUsed`. It is the node's memory that only swap or the OOM killer frees,
close to what the CPU and memory line counts. `MemUsed` is `MemTotal` less
`MemFree`, so it counts the page cache. It climbs toward 100% on any host
that has read files, whatever umbra holds. It thus does not say whether
the node has room for the device. The used memory is `MemTotal − MemFree − (FilePages −
Shmem) − SReclaimable`:

- `FilePages` is the node's page cache, which the kernel drops as needed.
- `Shmem` sits in the page cache, yet only swap frees it. It counts, as
  the cgroup's `shmem` does on the CPU and memory line.
- `SReclaimable` is the slab the kernel frees under pressure: its caches of
  file names and inodes, which reading files grows too.
- `Active(file)` plus `Inactive(file)`, the page cache's reclaim lists,
  give nearly the same figure, since `Shmem` sits on the anonymous lists.
  They differ on a few small sets of pages, each counted as dropped here:
  file pages locked in memory, ramfs pages, and the swap cache. A page of
  the swap cache has its copy in swap already. `FilePages` and `Shmem`
  name the page cache and the part of it that stays.
- The node's figure counts the kernel's own memory too, such as its page
  tables and unreclaimable slab. The cgroup's `anon` and `shmem` leave it
  out. It is the closest the node's fields allow.

A node meminfo that lacks one of these fields gives no figure. The kernel
updates each field on its own, so a read whose fields pass the total gives
0%.

Revised by #1287: `throttled` on the CPU and memory line is no longer the
growth of `throttled_usec` over the time. It is the growth of `nr_throttled`
over that of `nr_periods`: the share of the quota's periods in which the
quota stopped the cgroup. The kernel stops a cgroup on each CPU by itself,
and `throttled_usec` adds up the times of all of them. With several CPUs
stopped at once, it grows faster than the clock, so it gives no share of
time. The `cpu-limit` hint reads the same share, and fires from 10% on.

This decision builds on docs/adr/0023-phases-are-timed-and-reported.md and
docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md. Under
them, a phase drawn in place on a terminal shows one line: its name, its
work, its rate and the time left.

## Why

A slow network mount, a busy disk or a saturated link shows only after the
run, in a hint or in `umbra stats`. A person who watches a slow phase cannot
tell what holds it back. A throughput alone does not tell either: a disk
that reads 150 MB/s may be idle or saturated. The time spent waiting on the
resource tells.

## The decision

While a phase is drawn in place, a second line under it shows the
machine's IO:

```text
Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, 60% blocked
```

- **Where.** Only on a terminal, under the line of any phase drawn in place.
  It goes when the phase writes its `done.` or `failed.` line, which keeps
  no IO figures. Off a terminal and with `--quiet`, nothing shows.
- **Two resources**, in this order, each shown once it had traffic since
  the phase began:
  - `disk`: the machine's local block devices;
  - `network`: the network file systems and the traffic between the
    coordinator and its render nodes, summed. A phase mostly uses one of
    the two: loading and writing reach the mounts, rendering the render
    nodes. The hints at the end of a run tell them apart.
- **Format.** The throughput by direction, ↓ in (read, received) and ↑ out
  (written, sent), each left out when it is zero, with the rates formatted
  as the log formats them. Then `N% blocked`, the share of the time spent
  waiting on that resource, capped at 100%.
- **Sources, all for the whole machine**, so that a bottleneck another
  process causes shows too:
  - `disk`: the sectors of the whole disks in `/proc/diskstats`, not their
    partitions, nor loop or device-mapper devices. Blocked is the `some`
    total of the cgroup's `io.pressure`.
  - `network`: the bytes of the mounts plus the bytes over umbra's
    connections, by direction. For NFS, the bytes come from
    `/proc/self/mountstats`. For SMB, they come from `/proc/fs/cifs/Stats`,
    when the kernel has it. Other network file systems have no counters,
    and count for nothing. Blocked is the larger of two shares, since the
    two may overlap:
    - the mounts' READ and WRITE execute time, from the same mountstats.
      SMB has no time waited;
    - the time a send of umbra's stalls on a full socket buffer, counted
      while the stall lasts.
  A figure whose source is missing is left out, never shown as 0: no cgroup
  v2, no PSI, no NFS mount.
- **Window.** The last second, sampled at each redraw, every 100 ms.
- **Scope.** Each terminal shows its own machine. `umbra render` shows the
  coordinator's machine, which holds the render node it forks, and the
  traffic of all its connections. `umbra join` shows its machine. The
  protocol does not change.

`core` samples the machine (`include/umbra/core/machine_sample.h`), as it
measures a phase's IO for the report. The cluster module sums the bytes and
stalls of the process's connections. The app keeps each phase's samples of
the last second, and computes and draws the line
(`apps/umbra/machine_lines.h`).

## CPU and memory

A render slowed by a CPU quota, by contention for the CPUs or by memory
reclaim shows only after the run too, in the `cpu-limit` and `memory-limit`
hints and in the report's `system` figures. The CPU's use alone tells
nothing, since a CPU device keeps it at 100% by design. The signals are
throttling, pressure and headroom.

So a line of its own, between the phase's line and the IO line, shows the
CPU and the memory of umbra's cgroup:

```text
Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
  cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, 60% blocked
```

- **cpu.**
  - `N% busy`: the growth of `usage_usec` of the cgroup's `cpu.stat`, over
    the CPUs umbra may use: the lesser of the quota of `cpu.max` and the
    CPUs of the process's affinity. 100% means umbra uses all it may.
  - `throttled`: the growth of `cpu.stat`'s `throttled_usec`, the time the
    quota held the cgroup.
  - `pressure`: the growth of `cpu.pressure`'s `some` total, the time a
    thread was ready to run and had no CPU.
- **ram.**
  - `ram N%`: `anon` plus `shmem` of the cgroup's `memory.stat`, the memory
    only swap or the OOM killer frees, over `memory.max`. Without a limit,
    it is over `MemTotal` of `/proc/meminfo`. With a limit, the share is of
    the container's limit, not of the machine's RAM. The sizes show in the
    devices umbra lists as it starts.
  - `stalled`: the growth of `memory.pressure`'s `some` total.
- **One word for each resource's wait.** The IO line keeps `blocked`.
- **As the IO line.** A terminal only, nothing with `--quiet`, figures over
  the last second, redrawn every 100 ms. A figure without a source is left
  out: no quota gives no `throttled`, no PSI no `pressure` or `stalled`.
  The report and the hints take the pressure figures per frame (see *The
  hints the live figures feed*).

`core`'s sampler reads the cgroup's files with the parsers the report's
system figures use, and the app computes the shares from the same window
of samples as the IO line.

### GPUs

The device lines below give each GPU's waiting and the reason its clocks
slow down. Nothing says how much of the GPUs' time a limit lost, or
whether another process takes them. So, on a machine with at least one GPU
device, a line of its own comes under the CPU and memory line and above
the IO line:

```text
Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
  cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
  gpu 88% busy, 9% throttled, 15% others · vram 80%
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, 60% blocked
```

- **Figures**, each through NVML, over about the last second:
  - `N% busy`: the share of the time a kernel ran, `utilization.gpu` of
    `nvmlDeviceGetUtilizationRates`.
  - `throttled`: the share of the time the GPU ran slowed by its power or
    thermal limit, from the growth of `nvmlDeviceGetViolationStatus`'s
    counters between two heartbeats. The two limits may hold at once, so
    the larger growth counts, as the network's two shares blocked.
  - `others`: the share of the GPU's time taken by processes other than
    umbra's, from `nvmlDeviceGetProcessUtilization`. It is left out when
    umbra's process is not among the GPU's compute processes: NVML then
    names the processes from another PID namespace, as in a container, and
    cannot tell them apart.
  - `vram N%`: the memory used over the total. The sizes show in the
    devices umbra lists as it starts.
- **Several GPUs.** `busy`, `throttled` and `others` are the means over
  the machine's GPUs, as `cpu N%` is over its CPUs. The VRAM is the memory
  used over the total, both summed. A single GPU in trouble shows in its
  device line.
- **Source and transport.** NVML stays inside `libumbra-gpu.so`. The
  render node on the machine reads the figures with each device's, and its
  heartbeat carries them. The board keeps them as it keeps the device
  lines' figures. `umbra render` shows the GPUs of its own machine's render
  node, the one it forks: the board's GPU devices of the machine's host
  name. `umbra join` shows its own.
- **The mark.** `throttled` and `others` are figures of waiting, and the
  bottleneck's mark below marks them as it marks the CPU line's. `busy`
  and the VRAM are never marked.
- **As the other lines.** A terminal only, nothing with `--quiet`. A
  figure without a source is left out. Without a GPU device, or without
  NVML, there is no line. The report and the hints leave its figures out.

## Render devices

A render that waits on one device, or on one render node, shows only after
the run, in the report's waits for each device. A GPU slowed by heat or by
its power cap shows nowhere. The machine's lines cannot tell these apart:
they show one machine, and the devices of every render node render for the
coordinator.

So under a render phase (`Rendering <file>`), below the machine's lines,
a line for each device of the run:

```text
Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
  cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, 60% blocked
  render-01 cpu1   3% waiting, ram 62%, throttled: thermal
  render-02 gpu0  48% waiting, vram 29%
```

- **Figures.** The device interface gives each figure, each optional:
  - `N% waiting`: the time the device waited for passes over the last
    second, the wait in progress included, so a starved device shows near
    100% while it waits. umbra measures it itself, as the report's waits.
  - `ram N%` or `vram N%`: the memory in use over the total. A CPU device's
    is its NUMA node's memory that only swap or the OOM killer frees, over
    its `MemTotal`, from `/sys/devices/system/node/node<N>/meminfo`. A GPU
    device's is its VRAM, from NVML.
  - `throttled: <reason>`: `thermal` when a CPU node's cores'
    `thermal_throttle/core_throttle_count` grew since the last read, on x86
    alone. A GPU's is `thermal` for NVML's thermal clock event reasons, and
    `power` for its power cap or power brake. Nothing shows without a
    reason.
- **Heartbeat.** Each render node's heartbeat carries its devices' figures
  every second. The coordinator keeps the last of each device of each
  render node, on a board in `core`, and forgets a render node that is
  gone. `umbra render` shows every render node's devices, remote ones
  included. `umbra join` shows its own.
- **NVML.** The GPU module loads `libnvidia-ml.so.1` with `dlopen`, so a
  machine without it still renders, without the GPU's memory and slowdown.
- **Order.** By render node, then device, never mixing them. Render nodes go
  by host name in natural order (`render-2` before `render-10`), then by
  number. Within a render node, the CPU devices go first, then the GPU
  devices, each by index. The order holds across redraws.
- **Names.** A render node is named by its host name. Two render nodes of
  one name take their numbers after it: `render-01#3`.
- **Limit.** At most 8 lines. Past 8 devices, the 7 that waited most show,
  in the same order, then `… K more devices, at most P% waiting`.
- **As the other lines.** A terminal only, nothing with `--quiet`, a figure
  without a source left out. The report and the hints take the slowdowns
  per frame (see *The hints the live figures feed*).

## The hints the live figures feed

The live lines go when the phase ends. A run off a terminal, or with
`--quiet`, never shows them. So each bottleneck the lines show that no hint
covered gains a hint at the end of the run
(docs/adr/0025-a-run-ends-with-measured-hints.md). Hints are drawn from
what the report measured, so each figure reaches the stats report first,
per frame. The new fields keep the report's `schema` at 3.

Four rules join `cpu-limit`, `memory-limit`, `load-io`, `write-io`,
`network-buffer`, `film-interval` and `too-few-passes`. Each fires only
when a figure of the render and a figure of the system agree:

- **`cpu-pressure`**: `cpu.pressure`'s `some` was 10% of the frame or more,
  and the cgroup used under 90% of the CPUs it may use. `cpu-limit` does
  not fire. The remedy names the processes that take the CPUs:
  `top -o %CPU`, or umbra alone on the machine.
- **`memory-stall`**: `memory.pressure`'s `some` was 10% of the frame or
  more, with 1,000 major page faults or more. The cgroup did not reach its
  memory limit, so `memory-limit` does not fire. The remedy names the
  processes that hold the memory, `ps -eo rss,comm --sort=-rss`, and the
  swap, `si` and `so` in `vmstat 1`.
- **`device-throttled`**: a device was slowed down 10% of its render time
  or more. The hint names the device, its render node and the reason,
  `thermal` or `power`. The remedy is the machine's cooling, or the GPU's
  power limit.
- **`checkpoint-io`**: writing a checkpoint was blocked on IO half its time
  or more, under the same conditions as `write-io`, with its remedies.

The figures:

- **Per frame**, the `some` totals of the cgroup's `cpu.pressure` and
  `memory.pressure`, and the CPU time its threads ran, as seconds. They
  come from the files the CPU and memory line reads, summed over the frame
  by `core`'s `SystemMeter`. They are the machine's, as the line's are,
  for the coordinator and for each render node.
- **Per device**, the seconds it was slowed down, and the reason that
  slowed it longest. The coordinator counts them from the heartbeat that
  carries the device line's figures. Each heartbeat that says a device is
  slowed down counts the time since the heartbeat before. The report
  records them per render node and device. These hints need nothing more
  from the heartbeat.
  A render node's figures of a frame (`kFigures`) carry its two new CPU
  figures (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
- **Per checkpoint written**, its time, its bytes and its IO, as each
  product's write has them, from an `IoMeter` around the write.

A figure without a source is null, and its hint does not apply.

Two bottlenecks the lines show get no hint:

- **A device that waits.** `waiting_seconds` alone names no cause. The
  causes umbra knows have their hints already: `network-buffer`,
  `film-interval` and `too-few-passes`.
- **The machine's IO while a frame renders.** The checkpoint's IO has
  `checkpoint-io`, and the swap shows in `memory-stall`. A CPU device reads
  the tiles of its textures as it renders
  (docs/adr/0013-devices-render-from-their-own-memory.md). That IO counts
  in no figure of the report, so no hint covers it.

`cpu-pressure` needs the CPU time umbra used. When umbra keeps every CPU
it may use busy, its own threads outnumber the CPUs and explain the
pressure. The margin of 10% keeps the rule quiet for a frame whose CPUs
are all but busy.

## The bottleneck's mark

The lines give up to a dozen figures, redrawn every 100 ms. Reading them all
to find the one that matters is slow.

So the figure that says a resource holds the render back stands out. It is
drawn in reverse video:

```text
Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
  cpu 94% busy, 12% throttled, [31% pressure] · ram 68%, 3% stalled
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, [60% blocked]
  render-01 cpu1   3% waiting, ram 62%, [throttled: thermal]
```

Here `[...]` stands for the reverse video.

- **Reverse video, not a color.** SGR 7 swaps the terminal's own foreground
  and background, and SGR 27 swaps them back. It reads on any theme, needs
  no color, and is styling that `NO_COLOR` allows.
- **Only the figure.** The figure is marked, never the whole line, so the
  line still says which resource it is.
- **Only figures of waiting.** `blocked`, `throttled`, `pressure`,
  `stalled`, the GPU line's `throttled` and `others`, a device's
  `waiting`, the largest `waiting` of the devices not shown, and
  `throttled: <reason>`. The CPU's and the GPUs' use, a throughput, the
  memory used and the VRAM used are never marked: a high value is normal
  for them.
- **Hysteresis, one pair for every figure.** A share is marked once it
  reaches 25% of the last second, and unmarked once it falls below 15%. The
  mark thus does not flicker at each redraw. A figure left out at a redraw
  forgets its mark. `throttled: <reason>` has no share, and is marked while
  it shows.
- **Every figure over the threshold** is marked, each with its own
  hysteresis. Two bottlenecks may hold the render back at once.
- **A line opts in.** A line draws each figure of waiting through the
  phase's marks, under a key that names the figure. A new line marks its
  figures of waiting the same way.
- **Width.** The cut to the terminal's width gives an escape sequence no
  column, and never splits one. A line cut within a mark ends with a reset
  of every style.
- **As the lines it marks.** A terminal only, nothing with `--quiet`. The
  mark reaches neither the report nor the hints.

## Considered options

- **umbra's own IO only, from `getrusage`.** A disk another process keeps
  busy would not show, though it slows umbra all the same.
- **Throughput alone.** A rate does not say whether the resource is
  saturated. The time waited does.
- **The figures in the stats report.** The report tells after the run. The
  line tells while the phase runs, when a person can still act. The report
  records, per frame, the figures the hints read (see *The hints the live
  figures feed*). The rates of the IO line stay out of it.
- **Remote render nodes' machine figures on the coordinator's terminal.**
  The protocol would carry them in every heartbeat. Each render node's
  terminal shows its own machine already. The devices' figures are
  different: they say which device holds the run back, which only the
  coordinator sees across render nodes. So the heartbeat carries those.
- **A GPU's occupancy in its device line.** It is near 100% by design,
  and counts a small kernel as busy. The time waited says whether the GPU
  lacks work. The GPU line shows it for the machine, beside the time a
  limit or another process took, which say why a busy GPU renders slowly.
- **Devices ordered by their wait.** The lines would jump at each redraw,
  and a device would be hard to follow. The wait chooses only which
  devices show past the limit.
- **NVML linked.** umbra would not start on a machine without the
  driver's NVML.
- **Three resources: the disks, the mounts and the cluster's link.** The
  line grows long, and a phase mostly uses one of the mounts and the link.
  The hints at the end of a run tell the two apart.
- **The sum of the network's two shares blocked.** The mounts and the link
  may wait at once. Their sum would count that time twice, and could pass
  100% with neither saturated.
- **The CPU's use alone.** A CPU device runs the CPUs at 100% by design, so
  a busy CPU says nothing. The time throttled and the pressure say whether
  umbra wanted more than it had.
- **The memory in GiB, used of total.** The sizes are fixed for a run, and
  the devices listed at the start show them. A share reads at a glance.
- **The cgroup's `memory.current` as the memory used.** It counts the page
  cache, which the kernel drops as needed. A cgroup near its limit from
  cache alone is healthy.
- **A color for the mark, such as red.** A color may not read on every
  theme, and `NO_COLOR` turns it off. Reverse video uses the theme's own
  colors.
- **The whole line marked.** The line would no longer say which of its
  figures holds the render back.
- **Only the largest figure marked.** Two resources may hold the render
  back at once, and each must show.
- **One threshold.** A figure near it would be marked and unmarked at
  each redraw. Two shares, 25% and 15%, keep the mark steady.
- **A line for each disk, or for each mount.** A wide machine
  would fill the terminal. The resource that waits is what the line must
  show. `iostat` and `nfsiostat` break it down.

## Consequences

- A phase held back by a disk, a network mount or the link shows it while it
  runs.
- The line costs a read of a few small files every 100 ms, on the progress's
  own thread. The render's hot path is untouched.
- A process that shares the terminal and writes on it while the line shows
  may leave its line among the lines drawn in place, until they scroll. The
  render node that `umbra render` forks writes only its warnings there.
- Each heartbeat grows by a few bytes for each device.
- The GPU module reads NVML once a second for each GPU, on the render
  node's heartbeat thread. Its per-process figures allocate there, off the
  render's hot path.
- The figure that holds the render back stands out, in reverse video,
  while the render runs.
- `apps/umbra/README.md` and `apps/umbra/diagnostics.md` describe the lines
  and the mark.
- The run ends with a hint for a CPU taken by other processes, a machine
  short of memory, a device slowed down and a slow checkpoint, whether or
  not a terminal showed the lines. `apps/umbra/diagnostics.md` describes
  each new field of the report, and the four rules.
