# machine

The `machine` module reads the machine umbra runs on, from the kernel's
files and system calls. It gives the CPUs of each NUMA node, and where a
thread's memory lies. It gives the limits and the pressure of umbra's
cgroup, and the IO of the disks and of the network mounts. It samples the
process's threads for their waits on FUSE mounts. It also holds the live
figures of the render devices.

The module depends on `core`, `quantity`, `identity`, `diagnostic` and
`thread`. The devices read the topology and bind their memory through it.
`metric` reads the state of the system for the hints, and `apps/umbra`
samples the machine for the live progress. `pipeline` has the wait sampler
sample while its devices render.

Public headers (`include/umbra/base/machine/`):

- The NUMA nodes:
  - `cpu_topology.h`: the CPUs of each NUMA node, read from sysfs. It
    gives the model, the cores, the threads, the memory and the caches.
    It groups the cores by their cache sizes. It also gives the CPU's
    widest vector ISA. A CPU render device is one NUMA node
    (`docs/adr/0004-render-devices.md`). The file also parses a device's
    sysfs `numa_node` text, which the GPU loader reads for each GPU.
  - `memory_policy.h`: a thread's NUMA memory policy, and the node a page
    lies on, through the kernel's system calls. It binds the policy to a
    node and puts the old policy back. A CPU device binds the threads of
    its arena to its node
    (`docs/adr/0013-devices-render-from-their-own-memory.md`).
- What a phase and a frame measure of the system:
  - `io_wait.h`: what a phase spent on IO, read as the phase starts and
    ends. The time blocked on IO comes from the pressure stall
    information of umbra's cgroup v2. The major faults and the bytes read
    and written come from `getrusage`. Loading the stage and writing each
    product report them (`docs/adr/0023-phases-are-timed-and-reported.md`).
    The bytes read and written over the machine's network mounts come from
    `network_mounts.h`. The times sampled on FUSE mounts come from
    `wait_sampler.h`. The header also gives the time blocked that an IO
    hint reads: the larger of the two for the phase's file.
  - `network_mounts.h`: the bytes read and written over each NFS and SMB
    mount of the machine. It parses them from `/proc/self/mountstats` and
    `/proc/fs/cifs/Stats`. It also gives the time the NFS servers took on
    reads and writes. A network file system never reaches the block layer
    `getrusage` counts.
  - `system_figures.h`: the state of the system that a run's hints read,
    over a frame (`docs/adr/0025-a-run-ends-with-measured-hints.md`). It
    holds:
    - umbra's major faults;
    - its cgroup's memory and CPU limits;
    - how many times umbra reached the memory limit, and how long the CPU
      limit throttled it;
    - the CPUs umbra may run on;
    - its cgroup's CPU and memory pressure, and the CPU time it used.
  - `file_system.h`: the kind of file system a file is on: a local disk, a
    network mount or an other mount. The kind comes from the type of the
    file's mount in `/proc/self/mountinfo`. The IO hints read it. Its
    parser takes the file's text, so that tests give it fixtures.
- The waits on FUSE mounts, which the pressure stall information misses
  (`docs/adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md`):
  - `thread_wait.h`: whether one thread waits on a file, from the text of
    its `stat` and `syscall` files in `/proc`. It holds the numbers of the
    file system calls on x86-64 and arm64. It also gives the resource a
    wait on a file counts toward, from the file's mount: the disk for
    virtiofs, the network for a FUSE network mount. Its functions take
    text, so that tests give them fixtures.
  - `wait_sampler.h`: the process's wait sampler. A thread of its own
    samples every other thread, every 10 ms while a phase's IO is metered
    and every 100 ms while a render node renders. It sums the time sampled
    on the disk and on the network. The thread runs only while a span is
    open.
- The live figures (`docs/adr/0074-the-progress-shows-the-machines-io.md`):
  - `machine_sample.h`: the machine's counters that the live progress
    samples every 100 ms. They are the bytes of the disks and of the
    network mounts, and the time blocked on each, the sampled time
    included. The app adds umbra's connections to the network, and the
    render nodes' sampled waits from `live_waits.h`. The network mounts come from
    `network_mounts.h`. The sample also holds the cgroup's CPU time, quota
    and pressure, and its memory, limit and pressure. Its parsers take each
    file's text, so that tests give them fixtures.
  - `live_devices.h`: the board of the render devices' live figures: the
    time each waited for passes, its memory, its slowdown and a GPU's
    load. Render nodes and the coordinator node post to it, and the app's
    progress draws it.
  - `node_figures.h`: a NUMA node's live figures for its CPU device: its
    memory, from the node's meminfo, and its cores' thermal throttling.
  - `live_waits.h`: the board of the render nodes' sampled waits, by render
    node and host. A coordinator node posts each heartbeat's, and the IO
    line counts those of the render nodes of its machine
    (`docs/adr/0077-a-hello-names-the-render-nodes-host.md`).

Private headers (`src/base/machine/`):

- `cgroup.h`: finds and parses the files of umbra's cgroup v2 once, for
  `system_figures.h`, `io_wait.h` and `machine_sample.h`.

The tests are in `tests/base/machine/`.
