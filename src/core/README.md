# core

The foundation every other module depends on. It says what umbra is and how
the binary was built. It reports errors, diagnostics and the progress of
each phase. It holds the rules that every thread and every computation
follow: the floating point mode, the typed numbers and the assertions.

Public headers (`include/umbra/core/`):

- Identity of the binary:
  - `version.h`: the umbra version, from the CMake project.
  - `build_info.h`: the commit of the binary, with `-dirty` when the source
    tree has uncommitted changes. It also gives the build type, the target
    architecture and the compiler. Every build generates it.
- Errors and diagnostics:
  - `error.h`: `Error`, the error type, marked `[[nodiscard]]`. Functions
    return it as `std::expected<T, Error>`.
  - `log.h`: the messages the libraries log. Each message has a level and
    a component, and a threshold for each component filters it. The
    `UMBRA_LOG_*` macros format a message only when its level is enabled.
    Each enabled message goes to the sink installed at run time, and
    nowhere without one
    (`docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md`).
    `apps/umbra` decides how the user sees the messages.
  - `log_hook.h`: a log through a function handed over at run time, with
    the threshold it applies. It is header-only. The GPU module and the
    bridges linked into it link no umbra module, so they log through this
    hook.
  - `lazy_format.h`: a format string and its arguments, formatted only
    when asked. It is header-only for the same bridges. They take the
    message of a call's error this way, so a call that succeeds formats
    nothing.
  - `handle_owner.h`: the owner of a library's handle. It releases the
    handle with the library's own function. It is header-only for the same
    bridges.
- Phases and the system:
  - `progress.h`: the progress of each phase of umbra's work. Any thread
    counts it without allocating or locking. Each phase measures its time
    once, and reports it with its sizes when it finishes. The phase
    reports its begin and end to the sink installed at run time, and the
    sink reads its counters meanwhile. Without a sink, the phase only
    times itself. A notice that must stay in view, such as a cancel's
    countdown, goes to the same sink. `apps/umbra` decides how the user
    sees them.
  - `io_wait.h`: what a phase spent on IO, read as the phase starts and
    ends. The time blocked on IO comes from the pressure stall
    information of umbra's cgroup v2. The major faults and the bytes read
    and written come from `getrusage`. Loading the stage and writing each
    product report them (`docs/adr/0023-phases-are-timed-and-reported.md`).
    The bytes read and written over the machine's network mounts come from
    `network_mounts.h`.
  - `network_mounts.h`: the bytes each NFS and SMB mount of the machine
    moved, parsed from `/proc/self/mountstats` and `/proc/fs/cifs/Stats`,
    and the time the NFS servers took on reads and writes. A network file
    system never reaches the block layer `getrusage` counts.
  - `system_figures.h`: the state of the system that a run's hints read,
    over a frame (`docs/adr/0025-a-run-ends-with-measured-hints.md`). It
    holds:
    - umbra's major faults;
    - its cgroup's memory and CPU limits;
    - how many times umbra reached the memory limit, and how long the CPU
      limit throttled it;
    - the CPUs umbra may run on;
    - its cgroup's CPU and memory pressure, and the CPU time it used.
  - `file_system.h`: the kind of file system a file is on, a local disk, a
    network mount or an other mount, from the type of its mount in
    `/proc/self/mountinfo`. The IO hints read it. Its parser takes the
    file's text, so that tests give it fixtures.

  - `machine_sample.h`: the machine's counters that the live progress
    samples every 100 ms: the bytes of the disks and of the network mounts,
    and the time blocked on each. The app adds umbra's connections to the
    network. The network mounts come from `network_mounts.h`. It also
    samples the cgroup's CPU time, quota and pressure,
    and its memory, limit and pressure
    (`docs/adr/0074-the-progress-shows-the-machines-io.md`). Its parsers
    take each file's text, so that tests give them fixtures.

    `src/base/machine/cgroup.h` finds and parses the cgroup's files once, for
    `system_figures.h`, `io_wait.h` and `machine_sample.h`.
  - `live_devices.h`: the board of the render devices' live figures: the
    time each waited for passes, its memory, its slowdown and a GPU's
    load. Render nodes and the coordinator node post to it, and the app's
    progress draws it.
  - `node_figures.h`: a NUMA node's live figures for its CPU device: its
    memory, from the node's meminfo, and its cores' thermal throttling.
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
- Threads:
  - `floating_point.h`: the floating point mode of each thread. It flushes
    subnormal numbers to zero: FTZ and DAZ on x86-64, FZ on arm64.
  - `signal_stack.h`: each thread's alternate signal stack. The crash
    report of `apps/umbra` runs on it, so a stack overflow is reported
    too.
  - `thread_setup.h`: what each thread does first. That covers every
    thread umbra starts, and every oneTBB pool thread that enters one of
    umbra's arenas. It sets the floating point mode, the alternate signal
    stack and the thread's name.
- Typed numbers. These headers are single-source: they compile for the CPU
  and the GPU.
  - `quantity.h`: `Quantity<Unit, Rep>`, a number typed by its unit, and
    what a unit is (`docs/adr/0069-quantities-carry-their-unit.md`). It
    defines:
    - `Bytes`, with `kKiB`, `kMiB` and `kGiB`;
    - `Meters`;
    - `Radians` and `Degrees`, with `ToRadians` and `ToDegrees` between
      them.
  - `index.h`: `Index<Tag>`, a position in a sequence, and `Count<Tag>`,
    how many of a thing there are. The tag says what they number.
  - `fraction.h`: `Fraction`, a share of a whole. An assertion keeps it
    within [0, 1].
- Formatting, host-only:
  - `quantity_format.h`: the `std::formatter` of each typed number. A
    quantity shows its unit. It is scaled by SI or binary prefixes, by the
    divisions of time, or to the unit its format names. A fraction shows
    as a percentage. An index and a count show as numbers.
  - `number_format.h`: the durations, rates, sizes and counts umbra shows
    on stderr. The output is the same in every locale.
  - `plural.h`: the words of a count in the logged messages: "1 mesh",
    "3 meshes".
- Arithmetic:
  - `apportion.h`: shares of a whole, rounded to whole numbers that still
    add up to the whole. It uses Hamilton's method. The devices'
    percentages of a product's passes use it, and so do the cluster map's
    percentages.
  - `wrapping.h`: the wrapping multiply. It is the only overflow umbra
    means to happen.
- Compilation and contracts:
  - `single_source.h`: `UMBRA_HOST_DEVICE` marks the functions written
    once for the CPU and the GPU. clang compiles them for the CPU devices,
    and nvcc for the GPU devices. `UMBRA_NONBLOCKING` declares the
    functions of the hot path `[[clang::nonblocking]]` under clang, and
    is empty under nvcc. The header is in `core` so that `umbra::math`,
    which depends only on Imath and `core`, can mark its functions too.
  - `safety.h`: the `UMBRA_` annotation macros, for lifetimes,
    nullability, thread safety and unsafe buffer regions. It also holds
    the assertions of the invariants no type expresses
    (`docs/adr/0059-invariants-no-type-expresses-are-asserted.md`). Each
    assertion aborts with its message:
    - `UMBRA_ASSERT`, `UMBRA_DEBUG_ASSERT` and `UMBRA_UNREACHABLE`;
    - `UMBRA_EXPECTS` and `UMBRA_ENSURES`, the contracts of the rendering
      code.
