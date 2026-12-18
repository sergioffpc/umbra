# The progress shows the machine's IO, to find a bottleneck as it happens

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
  The report and the hints do not change.

`core`'s sampler reads the cgroup's files with the parsers the report's
system figures use, and the app computes the shares from the same window
of samples as the IO line.

## Considered options

- **umbra's own IO only, from `getrusage`.** A disk another process keeps
  busy would not show, though it slows umbra all the same.
- **Throughput alone.** A rate does not say whether the resource is
  saturated. The time waited does.
- **The figures in the stats report.** The report tells after the run. The
  line tells while the phase runs, when a person can still act. Recording
  the figures in the report is a decision of its own.
- **Remote render nodes' figures on the coordinator's terminal.** The
  protocol would carry them in every heartbeat. Each render node's terminal
  shows its own machine already.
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
- `apps/umbra/README.md` and `apps/umbra/diagnostics.md` describe the line.
