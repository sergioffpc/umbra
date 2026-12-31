# machine

The `machine` module reads the machine that umbra runs on, from the files and
system calls of Linux. It answers three questions:

- What is the machine made of? Its processors, and the memory next to each.
- What holds umbra back? Waits for files, limits on memory and processors,
  heat.
- How are the render devices doing, right now?

Each header explains its idea in full. This page says where to find what.

The module depends on `core`, `quantity`, `identity`, `diagnostic` and
`thread`. The devices read the topology and bind their memory through it.
`metric` reads the state of the system for the hints, and `apps/umbra`
samples the machine for the live progress. `pipeline` has the wait sampler
sample while its devices render.

Public headers (`include/umbra/base/machine/`):

- The NUMA nodes, groups of cores with memory of their own:
  - `cpu_topology.h`: the nodes of the machine, read from sysfs. For each
    node, it gives the model, the cores, the threads, the memory and the
    caches, with the cores grouped by their cache sizes. It also gives the
    CPU's widest vector instructions. A CPU render device is one NUMA node
    (`docs/adr/0004-render-devices.md`). The file also parses a device's
    sysfs `numa_node` text, which the GPU loader reads for each GPU.
  - `memory_policy.h`: on which node a thread's memory lies, and the node
    that a page lies on. It binds a thread to a node, and puts the old
    policy back. A CPU device binds the threads of its arena to its node
    (`docs/adr/0013-devices-render-from-their-own-memory.md`).
  - `cpu_affinity.h`: the CPUs that a thread may run on, its affinity. It
    keeps every thread of the process, and those that it starts later, on
    some CPUs. `umbra denoise --devices=cpu0` keeps its denoiser on the cores
    of node 0 so, since the denoiser's arena is not umbra's to bind.
- What a phase and a frame measure of the system:
  - `io_wait.h`: how long a phase waited for files, and how much was read
    and written meanwhile. The meter is read as the phase starts and ends.
    Loading the stage, writing each product and writing each checkpoint
    use it (`docs/adr/0023-phases-are-timed-and-reported.md`). It explains
    pressure stall information (PSI), the kernel's measure of waits, and
    the page cache. Its other sources are `getrusage`, `network_mounts.h`
    and `wait_sampler.h`. It also gives the time blocked that an IO hint
    reads: the larger of PSI's and the sampled time for the phase's file.
  - `network_mounts.h`: the bytes read and written over each NFS and SMB
    mount of the machine, from `/proc/self/mountstats` and
    `/proc/fs/cifs/Stats`. `getrusage` does not count them. It also gives
    the time that the NFS reads and writes took.
  - `system_figures.h`: the state of the system over a frame, which a
    run's hints read (`docs/adr/0025-a-run-ends-with-measured-hints.md`).
    It explains CPU throttling and memory reclaim. It holds:
    - umbra's major faults;
    - its cgroup's memory and CPU limits;
    - how many times umbra reached the memory limit;
    - how many periods of the CPU limit passed, in how many of them the limit
      stopped umbra, and the kernel's throttled time;
    - the CPUs umbra may run on;
    - its cgroup's CPU and memory pressure, and the CPU time it used.
  - `file_system.h`: the kind of file system a file is on: a local disk, a
    network mount or an other mount. The kind comes from the type of the
    file's mount in `/proc/self/mountinfo`. The IO hints read it.
- The waits on FUSE mounts, file systems that a server outside the kernel
  serves. PSI misses most of them
  (`docs/adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md`):
  - `thread_wait.h`: whether one thread waits on a file, from the text of
    its `stat` and `syscall` files in `/proc`. It holds the numbers of the
    file system calls on x86-64 and arm64. It also gives the resource that
    a wait counts toward, from the file's mount: the disk for virtiofs,
    the network for a FUSE network mount.
  - `wait_sampler.h`: the process's wait sampler. A thread of its own
    looks at every other thread, every 10 ms while a phase's IO is metered
    and every 100 ms while a render node renders. It sums the time that it
    finds them waiting on the disk and on the network. The thread runs
    only while a span is open.
- The live figures (`docs/adr/0074-the-progress-shows-the-machines-io.md`):
  - `machine_sample.h`: the machine's counters, which the live progress
    samples every 100 ms. It explains how the growth of a counter becomes
    a rate or a share. The counters are:
    - the bytes of the disks and of the network mounts, and the time
      blocked on each, the sampled time included;
    - the cgroup's CPU time, quota, periods and pressure;
    - the cgroup's memory, limit and pressure.

    The app adds umbra's connections to the network, the render devices
    of `live_devices.h` and the render nodes' waits of `live_waits.h`.
  - `live_devices.h`: the board of the render devices' live figures: the
    time each waited for passes, its memory, its slowdown and a GPU's
    load. Render nodes and the coordinator node post to it, and the app's
    progress draws it.
  - `node_figures.h`: a NUMA node's live figures for its CPU device: its
    used memory, and whether heat slows its cores.
  - `live_waits.h`: the board of the render nodes' sampled waits, by render
    node and host. A coordinator node posts each heartbeat's, and the IO
    line counts those of the render nodes of its machine
    (`docs/adr/0077-a-hello-names-the-render-nodes-host.md`).

Private headers (`src/base/machine/`):

- `cgroup.h`: finds and reads the files of umbra's cgroup v2, the group of
  processes that Linux counts and limits together. It explains what a cgroup
  is. Other files of the module also read files of `/proc` through it.

The parsers take the text of a kernel file, and not its path, so that the
tests give them texts of their own. The tests are in `tests/base/machine/`.
