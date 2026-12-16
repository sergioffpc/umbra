# core

The foundation every other module depends on: what umbra is and how it was
built, how errors are reported, and the per-thread and arithmetic rules all
code follows.

Public headers (`include/umbra/core/`):

- `version.h`: the umbra version, from the CMake project.
- `build_info.h`: the commit (with `-dirty`), build type, target architecture
  and compiler of the binary, generated on every build.
- `error.h`: the `[[nodiscard]]` error type, returned as
  `std::expected<T, Error>`.
- `log.h`: the messages the libraries log, at a level and from a
  component, filtered by level per component, and the `UMBRA_LOG_*` macros,
  which format a message only when its level is enabled; each enabled
  message goes, unformatted, to the sink installed at run time, and
  nowhere without one (see
  `docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md`). How
  the user sees them is `apps/umbra`'s.
- `log_hook.h`: a log through a function handed over at run time, and the
  threshold it applies, header-only: the GPU module and the bridges linked
  into it, which link no umbra module, log through umbra's diagnostics with
  it.
- `handle_owner.h`: the owner of a library's handle, which releases it with
  the library's function, header-only for the same bridges.
- `lazy_format.h`: a format string and its arguments, formatted only when
  asked, header-only for the same bridges: they take the message of a
  call's error this way, so that a call that succeeds formats nothing.
- `progress.h`: the progress of each phase of umbra's work, counted from
  any thread without allocating or locking, and the one measurement of
  each phase's time, reported with the phase's sizes when it finishes; the
  phase reports its begin and end to the sink installed at run time, which
  reads its counters meanwhile, and only times itself without one. A
  notice that must stay in view, as a cancel's countdown, goes to the same
  sink. How the user sees them is `apps/umbra`'s.
- `io_wait.h`: the time a phase spent blocked on IO, from the pressure stall
  information of umbra's cgroup v2, and the major faults and bytes umbra
  read and wrote, from `getrusage`, each read as the phase starts and ends.
  Loading the stage and writing each product report them (see
  `docs/adr/0023-phases-are-timed-and-reported.md`).
- `system_figures.h`: the state of the system a run's hints read, over a
  frame: umbra's major faults, its cgroup's memory and CPU limits, the
  times it reached them and the time they throttled it, the CPUs umbra may
  run on, and whether a file is on a network mount (see
  `docs/adr/0025-a-run-ends-with-measured-hints.md`). The cgroup's files
  are found and parsed once, for it and `io_wait.h`, in `src/core/cgroup.h`.
- `number_format.h`: the durations, rates, sizes and counts umbra shows on
  stderr, whatever the locale.
- `quantity.h`: `Quantity<Unit, Rep>`, a number typed by its unit, and what
  a unit is; `Bytes`, with `kKiB`, `kMiB` and `kGiB`; `Meters`; and
  `Radians` and `Degrees`, with `ToRadians` and `ToDegrees` between them
  (see `docs/adr/0069-quantities-carry-their-unit.md`). Single-source.
- `index.h`: `Index<Tag>` and `Count<Tag>`, a position in a sequence and how
  many of a thing there are, typed by what they number. Single-source.
- `fraction.h`: `Fraction`, a share of a whole, asserted within [0, 1].
  Single-source.
- `quantity_format.h`: the `std::formatter` of each, host-only: a quantity
  with its unit, scaled by SI or binary prefixes or the divisions of time,
  or in the unit its format fixes; a fraction as a percentage; an index and
  a count as numbers.
- `apportion.h`: shares of a whole rounded to whole numbers that still add
  up, by Hamilton's method: the devices' percentages of a product's passes
  and the cluster map's percentages.
- `plural.h`: the words of a count in the messages logged ("1 mesh",
  "3 meshes").
- `cpu_topology.h`: the CPUs of each NUMA node, read from sysfs (model,
  cores, threads, memory, caches with the cores grouped by cache sizes), and
  the CPU's widest vector ISA. A CPU render device is one NUMA node (see
  `docs/adr/0004-render-devices.md`). It also parses a device's sysfs
  `numa_node` text, which the GPU loader reads for each GPU.
- `memory_policy.h`: a thread's NUMA memory policy, bound to a node and put
  back, and the node a page lies on, through the kernel's system calls. A
  CPU device binds the threads of its arena to its node (see
  `docs/adr/0013-devices-render-from-their-own-memory.md`).
- `single_source.h`: `UMBRA_HOST_DEVICE`, which marks the functions written
  once for the CPU and the GPU: clang compiles them for the CPU devices, and
  nvcc for the GPU devices. `UMBRA_NONBLOCKING` declares those of the hot
  path `[[clang::nonblocking]]` for clang, and nothing for nvcc. It is
  core's so that `umbra::math`, which depends on Imath and core alone,
  marks its functions with it too.
- `wrapping.h`: wrapping multiply, the only intentional overflow.
- `floating_point.h`: the per-thread FTZ/DAZ (FZ on arm64) configuration.
- `signal_stack.h`: each thread's alternate signal stack, on which the
  crash report of `apps/umbra` runs, so that a stack overflow is reported.
- `thread_setup.h`: what every thread umbra starts, and every oneTBB pool
  thread entering an arena of umbra's, does first: its floating point, its
  alternate signal stack and its name.
- `safety.h`: the `UMBRA_` annotation macros for lifetimes, nullability,
  thread safety and unsafe buffer regions, and the assertions of the
  invariants no type expresses, which abort with their message
  (`UMBRA_ASSERT`, `UMBRA_DEBUG_ASSERT`, `UMBRA_UNREACHABLE`), those of the
  rendering code's contracts among them (`UMBRA_EXPECTS`,
  `UMBRA_ENSURES`; see
  `docs/adr/0059-invariants-no-type-expresses-are-asserted.md`).
