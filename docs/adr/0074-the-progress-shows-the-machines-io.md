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
  block IO ↓150.0 ↑30.0 MB/s, 35% blocked · network mounts ↓90.0 MB/s, 60% blocked · cluster link ↓1.1 GB/s ↑4.0 MB/s, 2% blocked
```

- **Where.** Only on a terminal, under the line of any phase drawn in place.
  It goes when the phase writes its `done.` or `failed.` line, which keeps
  no IO figures. Off a terminal and with `--quiet`, nothing shows.
- **Three resources**, in this order, each shown once it had traffic since
  the phase began:
  - `block IO`: the machine's local block devices;
  - `network mounts`: the network file systems;
  - `cluster link`: the traffic between the coordinator and its render
    nodes.
- **Format.** The throughput by direction, ↓ in (read, received) and ↑ out
  (written, sent), each left out when it is zero, with the rates formatted
  as the log formats them. Then `N% blocked`, the share of the time spent
  waiting on that resource, capped at 100%.
- **Sources, all for the whole machine**, so that a bottleneck another
  process causes shows too:
  - `block IO`: the sectors of the whole disks in `/proc/diskstats`, not
    their partitions, nor loop or device-mapper devices. Blocked is the
    `some` total of the cgroup's `io.pressure`.
  - `network mounts`: for NFS, the bytes and the READ and WRITE execute time
    of `/proc/self/mountstats`. For SMB, the bytes of `/proc/fs/cifs/Stats`,
    when the kernel has it. SMB has no time waited. Other network file
    systems have no counters, and count for nothing.
  - `cluster link`: the bytes over umbra's connections. Blocked is the time
    a send stalls on a full socket buffer, counted while the stall lasts.
  A figure whose source is missing is left out, never shown as 0: no cgroup
  v2, no PSI, no NFS mount.
- **Window.** The last second, sampled at each redraw, every 100 ms.
- **Scope.** Each terminal shows its own machine. `umbra render` shows the
  coordinator's machine, which holds the render node it forks, and the
  cluster link of all its connections. `umbra join` shows its machine. The
  protocol does not change.

`core` samples the machine (`include/umbra/core/machine_sample.h`), as it
measures a phase's IO for the report. The cluster module sums the bytes and
stalls of the process's connections. The app keeps each phase's samples of
the last second, and computes and draws the line
(`apps/umbra/machine_lines.h`).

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
- **A line for each device of block IO, or for each mount.** A wide machine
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
