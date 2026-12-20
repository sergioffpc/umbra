# Waits on FUSE mounts are sampled from system calls

Revised by docs/adr/0077-a-hello-names-the-render-nodes-host.md. A render
node's heartbeat carries its sampled times, from the moment it has the run.
`umbra render`'s IO line takes the largest of its own share and the shares
of the render nodes of its machine, the one it forks among them. So the
stage's load and the textures' reads show on its terminal.

This decision revises two records:

- docs/adr/0023-phases-are-timed-and-reported.md. Its `blocked_seconds`
  stays the PSI of umbra's cgroup. The load, each write and each checkpoint
  gain two sampled times beside it. ADR 0023 rejected each thread's off-CPU
  time, since it counts every wait. This decision samples the threads too,
  and counts only a wait in a file system call on a FUSE mount.
- docs/adr/0074-the-progress-shows-the-machines-io.md. The IO line's
  `blocked` is the larger of the share it showed and a sampled share. Its
  `load-io`, `write-io` and `checkpoint-io` hints read the larger of the two
  times. ADR 0074 says the machine's IO while a frame renders counts in no
  figure. The live line now counts its waits on a FUSE mount. The report
  still holds no figure of it.

## Why

umbra measures the time a phase waits on IO with the pressure stall
information (PSI) of its cgroup, `io.pressure` `some`. The kernel counts a
sleep there only where its own code marks the sleep as an IO wait: in the
block layer, and on a page that is being read.

A FUSE file system runs in a server outside the kernel. The kernel hands a
read to the server, and the calling thread sleeps until the server answers.
virtiofs works the same way, with the host of a virtual machine as its
server. That sleep is interruptible (`S`), as a sleep on a pipe is. PSI does
not count it.

Measured in the devcontainer on arm64, where `/workspaces/umbra` is virtiofs
and `/workspaces` is xfs. Each read is a 1 GiB file with its cache dropped.
The share is the growth of `io.pressure` `some` over the time the reader
spent off the CPU:

| Read | virtiofs | xfs |
|---|---|---|
| `O_DIRECT`, 1 MiB | 0–6% | 11–88% |
| buffered, sequential | 5–44% | up to about 90–136% |
| random, 4 KiB | 11–38% | 6–32% |

The figures match the kernel's accounting. A buffered read that waits on
readahead counts. A call that waits on the FUSE server does not.

So on a virtiofs mount, the live progress showed the disk near 0% blocked
while the render waited on the host's disk. The `load-io` and `write-io`
hints missed it.

Three more measurements chose the signal, on a 512 MiB file read with
`O_DIRECT` in 4 KiB from the same virtiofs mount:

- The reading thread showed `S` inside system call 65, `readv` on arm64, in
  about half of the samples taken every 2 ms.
- `/proc/self/task/*/wchan` read `0`. So a FUSE wait cannot be recognised
  by the kernel symbol it sleeps in.
- `/sys/fs/fuse/connections/` was empty. virtiofs lists no connection
  there.

## The decision

1. **A thread of its own samples the process's threads.** Each process of
   umbra has one wait sampler. Its thread, `wait sampler`, looks at every
   other thread of the process, again and again. Each look is a sample.
2. **The signal is a sleep in a file system call on a descriptor of a FUSE
   mount.** A sample reads two files of each thread:
   - `/proc/self/task/<tid>/syscall`: the system call the thread sleeps in,
     with its arguments;
   - `/proc/self/task/<tid>/stat`: the thread's state.

   A sample is a wait when three things hold:
   - the thread is in `S` or `D`;
   - the thread is in a read, a write or a sync that takes a file descriptor
     first: `read`, `pread64`, `readv`, `preadv`, `preadv2`, `write`,
     `pwrite64`, `writev`, `pwritev`, `pwritev2`, `fsync`, `fdatasync`,
     `sync_file_range` and `syncfs`. x86-64 and arm64 number them their own
     way;
   - the descriptor's file is on a FUSE mount. `/proc/self/fd/<fd>` links to
     the file's path. The path's mount in `/proc/self/mountinfo` gives the
     file system, as the IO hints classify it.
3. **The mount's type decides the resource.**

   | Mount | Counts toward |
   |---|---|
   | `virtiofs` | the disk |
   | a FUSE network mount: `fuse.sshfs`, `fuse.s3fs`, `fuse.gcsfuse`, `fuse.rclone`, `fuse.juicefs` | the network |
   | any other FUSE file system, and every other file system | neither |

   A local disk keeps PSI, and NFS and SMB keep their own counters. Nothing
   says what an unknown FUSE file system waits on.
4. **A sample counts one interval, once for a resource.** A sample that
   catches at least one thread waiting on a resource adds one sampling
   interval to that resource's time. Ten threads that wait at once add one
   interval too. So the time is a wall time, as PSI's `some` is, and the two
   compare. A span that opens or closes brings the next sample forward. The
   sample before it then counts only the time to that next sample. So the
   sampled time never passes the wall time.
5. **The sampler runs only while something reads it.**

   | While | A sample every |
   |---|---|
   | an IO meter measures a phase: loading the stage, writing a product, writing a checkpoint | 10 ms |
   | a render node's devices render | 100 ms |

   A CPU device reads the tiles of its textures through OpenImageIO while it
   renders (docs/adr/0013-devices-render-from-their-own-memory.md). With
   both at once, the sampler samples every 10 ms. With neither, its thread
   does not exist. It runs with or without a terminal, and with `--quiet`.
6. **The live progress shows the larger share.** The machine sample that the
   progress reads holds the sampled time of the disk and of the network. The
   IO line's `disk … blocked` is the larger of the PSI share and the sampled
   disk share. A sampled share of zero shows nothing where PSI is missing. Its `network … blocked` is the larger of the share ADR 0074
   gives and the sampled network share. The two may overlap, so they do not
   add up. No counter holds the bytes of a FUSE mount. So a resource with a
   sampled wait since the phase began shows, even with no traffic.
7. **The hints read the larger time.** `load-io`, `write-io` and
   `checkpoint-io` set the phase's time against the larger of two times:
   `blocked_seconds`, and the sampled time of the resource the phase's file
   is on. A file on virtiofs reads the disk's. A file on a FUSE network
   mount reads the network's. A file on any other file system reads
   `blocked_seconds` alone, as before.
8. **The report holds the sampled times.** `load`, each `write` and each of
   `checkpoints[]` gain `sampled_disk_blocked_seconds` and
   `sampled_network_blocked_seconds`. `blocked_seconds` stays PSI alone.
   Each new field is null without a source: when no thread's `syscall` can
   be read. It is 0 when no sample caught a wait. `schema` stays 3. A
   render node's figures of a frame (`kFigures`) carry the load's two times
   (docs/adr/0057-the-protocol-has-no-version-of-its-own.md). The render
   phase gains no figure in the report.
9. **Two waits are not sampled.** A page fault of a mapped file is no system
   call. OpenUSD maps a `.usdc` layer, so its reads are page faults. A call
   that takes a path, such as `openat` or `stat`, names no descriptor. PSI
   keeps counting what it counts of both.

`machine` owns the sampler (`include/umbra/base/machine/wait_sampler.h`) and
the decision for one sample (`include/umbra/base/machine/thread_wait.h`).
The decision is a set of functions of the files' text, tested with
fixtures. Only the sampler's thread reads `/proc`.

## The cost

A sample opens and reads one file for each thread, `syscall`. It reads three
more for a thread asleep in a file system call: `stat`, the descriptor's
link, and `mountinfo`.

Measured on x86-64 with 64 hardware threads, loaded by builds. A process of
128 threads asleep in `futex` costs the sampler about 1.4 ms of CPU a
sample: 11 µs a thread, 7 µs of it to open, read and close `syscall`. That
is 14% of one core every 10 ms, and 1.5% of one core every 100 ms.

The kernel answers `running` for a thread that is not asleep, without
stopping it. For a thread asleep, it takes that thread's run queue lock for
an instant. The sampler takes no lock that a device's thread takes. It
allocates on its own thread, off the render's hot path
(docs/adr/0003-no-allocations-on-the-hot-path.md).

The resolution is one interval. A phase of 1 s, the shortest a hint is given
for, holds 100 samples. A wait shorter than an interval is caught in
proportion to its length. A sampler's thread that the machine delays takes
fewer samples, and undercounts.

## Considered options

- **The symbol a thread sleeps in, `/proc/self/task/*/wchan`.** It read `0`
  in the devcontainer.
- **The FUSE connections' counters under `/sys/fs/fuse/connections/`.**
  virtiofs lists none, and a container often does not see them.
- **Delay accounting.** It is off by default since Linux 5.14, and needs
  root to turn on, as ADR 0023 found.
- **Each thread's off-CPU time, from `schedstat`.** It counts a thread
  idle in the pool as much as one that waits on a file.
- **Wrapping the reads and writes.** OpenUSD and OpenImageIO do their own
  IO, as ADR 0023 found.
- **The sampled time in place of PSI on a FUSE mount.** PSI counts the
  readahead of a buffered read and the page faults of a mapped file, which
  the samples miss. The larger of the two loses neither.
- **One interval for each thread that waits.** Sixteen threads that wait
  at once would count sixteen times the wall time. The time would no longer
  compare with PSI's, nor with the phase's.
- **Sampling all the time.** The samples would cost a process that reads
  no file. Nothing reads them outside a metered phase and a render.
- **Each thread's `syscall` kept open between samples.** A read alone costs
  a quarter of an open, a read and a close. But the sampler would hold one
  file descriptor for each thread for a whole render. The texture cache
  needs the process's descriptors.
- **Page faults sampled too.** A thread in a page fault shows -1 for its
  system call, and no file. Telling which file it faults on needs the
  thread's registers and the process's maps.
- **A third resource on the IO line, for an other mount.** The line would
  grow, and a virtiofs mount is a directory of the host's disk.

## Consequences

- On a virtiofs mount, the live progress shows a phase that waits on the
  host's disk, and `load-io`, `write-io` and `checkpoint-io` fire on it.
- Each process samples its own threads. `umbra render` draws the progress
  in the coordinator node's process. So its IO line shows the sampled waits
  of the coordinator node's own threads: the writes and the checkpoints. The
  render node it forks loads the stage and reads the textures in a process
  of its own. Those waits reach the report and the `load-io` hint, not the
  coordinator node's terminal. `umbra join` shows its own.
- A process gains one thread, `wait sampler`, while a phase is metered or a
  render node renders. The thread stacks list it
  (docs/adr/0033-diagnostic-signals-are-handled-in-process.md).
- A load whose layers are all mapped `.usdc` files still shows little: its
  reads are page faults.
- The sampled times are umbra's own threads'. Another process that waits on
  the same mount adds nothing, unlike PSI outside a container.
- The share that the samples count of a cold `O_DIRECT` read on virtiofs is
  not measured here. The machine this decision was built on is x86-64 with
  no FUSE mount. There, the same signal was read for a reader of an ext4
  file, against its time off the CPU:

  | Read | Asleep in its `read`, by the signal | PSI |
  |---|---|---|
  | `O_DIRECT`, 1 MiB | 95–112% | 2–84% |
  | `O_DIRECT`, 4 KiB | 49–64% | 7–45% |
- `apps/umbra/diagnostics.md` says which figures are sampled, at what
  resolution, and what they miss.
