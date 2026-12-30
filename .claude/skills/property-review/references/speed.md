# Question 2: is it fast, and does it grow?

The four properties of this question decide what a render costs: its time,
its memory, and what more hardware or a larger scene does to both. They are
measured. Reading the code finds candidates, and a number settles each one.

- [Performance](#performance)
- [Scalability](#scalability)
- [Memory](#memory)
- [Concurrency](#concurrency)

## Performance

**Question.** Does the code spend its time on the work, and nothing else?

**Applies to.** The hot path: `render/backend/*`, `device/cpu`, `device/gpu`
and `device/memory`. Off the hot path: the sync and the commit of
`render/frontend/*`, the merge of films in `network/service` and
`coordinator/run`, and the writers of `coordinator/image` and `movie`.

**umbra's standard.**

- The third quality goal of `docs/architecture.md`, and its section *The hot
  path*: the hot path allocates no memory, takes no lock and does no IO.
- ADRs 0003, 0011, 0071, 0086 and 0092. On a GPU, ADR 0091.
- **Benchmarks** in `CONTRIBUTING.md`, and `bench/README.md`.

**Tools already check.**

- clang rejects a call from a `[[clang::nonblocking]]` function to one that
  is not.
- The tests of the `rtsan` preset fail when such a function allocates, locks
  or blocks.
- *The hot path* says what neither sees, and leaves to review: a page fault,
  and a variable that several threads write.

**Take stock of.** Every loop of the target that runs for each sample, with what it
reads and writes at each turn. Off the hot path, every step of the sync and
the commit, with what its time grows with.

**Look for.**

On the hot path:

- memory touched for the first time, or mapped from a file, so that a sample
  waits for a page;
- a variable that two threads write, or two variables of two threads on one
  cache line;
- a layout that makes a stage read whole structures to use one field of each;
- a branch in an inner loop that no predictor can learn;
- a call through a pointer for every sample;
- work repeated for every sample whose result is the same for the image tile,
  the frame or the commit;
- a large structure copied by value;
- a loop that the compiler cannot vectorize, for a reason that a small change
  removes.

Off the hot path:

- an algorithm whose time grows with the square of the prims, the instances
  or the lights;
- a step of the sync or the commit that one thread does while the others
  wait;
- a second copy of data on its way from the host to a device.

On a GPU:

- a transfer or a wait for the device at every step;
- a launch for a batch too small to fill the device;
- code of umbra's own that a library of NVIDIA's already provides.

**Proof.**

- `python3 -m forge bench --tier micro --filter <regex>` times the cases
  whose name matches. `python3 -m forge bench --compare BASE NEW` compares
  two runs.
- `perf stat` and `perf record` on a benchmark's executable, as *A CPU* of
  `bench/README.md` shows.
- Only the numbers of the release preset count, and only on one machine.
- No number has a threshold. A slower number is a finding only with its cost
  stated: how much, of which phase, on which stage.

## Scalability

**Question.** Does twice the hardware give nearly twice the speed, and does
twice the scene cost about twice?

**Applies to.** `device/pipeline`, `device/cpu`, `device/gpu`,
`network/service`, `network/protocol`, `coordinator/run`, `contract/pass`,
`contract/film`, and the sync and commit of `render/frontend/*`.

**umbra's standard.**

- The second quality goal of `docs/architecture.md`: every CPU NUMA node, or
  every GPU, renders the same frame at once, and no device waits on
  another's memory.
- *Sample passes from one counter*, *A distributed render* and *Threads* in
  `docs/architecture.md`.
- ADRs 0001, 0004, 0013, 0036, 0040, 0064, 0071, 0094, 0096 and 0097.
- A copy of the scene per device is decided (ADR 0013), and is no finding.

**Tools already check.** Nothing. Only a measurement shows how a render
grows.

**Take stock of.** Everything that devices, threads or render nodes share: each lock,
counter, queue and message, with what its cost grows with.

**Look for.**

What grows with the devices, the threads or the render nodes:

- a lock that every device takes, held for longer than a read and an update
  of a small state;
- work that the coordinator node does on one thread for every render node,
  for every pixel or for every pass;
- a unit of work so small that the devices queue at the counter, or so large
  that one slow device holds the end of a frame;
- messages whose count or size grows with the render nodes times the image
  tiles;
- a merge that walks every pixel for every render node at every pass;
- memory that a thread of one NUMA node touches first and a thread of another
  node reads.

What grows with the scene:

- an algorithm whose cost grows faster than the count of prims, instances,
  lights, textures, render vars, pixels or frames;
- a table of a fixed size, or a count held in too few bits. Say where the
  limit is, and what happens beyond it: an error, or a wrong image.

**Proof.**

- The cases of `umbra_device_pipeline_benchmarks`, which time the merge of
  the devices' films and how devices share the work, as the render nodes
  grow (`bench/README.md`).
- The devices' occupancy that the macro cases report: the seconds that the
  devices rendered, over the devices times the wall time.
- The devices' figures and the bottleneck's mark of a run's report
  (`apps/umbra/diagnostics.md`).
- The speed-up from one device to n, against n, is the figure to give.
- Without the hardware, the finding is *suspected*, and the report names the
  two runs to compare.

## Memory

**Question.** Does a production scene fit, and does each byte have one owner
and one reason?

**Applies to.** `device/memory`, `device/cpu`, `device/gpu`,
`device/pipeline`, `render/frontend/commit`, `scene` and `session`,
`contract/film`, `coordinator/checkpoint` and `coordinator/image`.

**umbra's standard.**

- ADR 0013: a device renders from its own memory. One copy per device is
  decided.
- ADR 0064: an allocation is placed by its thread and counted by its device.
- ADR 0092: the CPU's path buffer grows with its data.
- ADR 0101: what a scene takes is estimated per device, as a range.
- **Memory and ownership** and **Lifetimes** in `CONTRIBUTING.md`.
- glibc's malloc is kept. That is decided.

**Tools already check.**

- Lifetimes and nullability, which annotations declare.
- A buffer read without a check, outside a `// SAFETY:` region.
- The `asan` preset: a use after a free, a leak.

**Take stock of.** Every buffer that lives longer than one call: its owner, its size
in terms of the scene, when it is allocated and freed, and who counts it.

**Look for.**

- A copy that stays alive after the commit and that nothing reads: the
  stage's, the host's and the device's at once.
- A peak far above the steady state: two copies alive while one replaces the
  other.
- Memory that grows from frame to frame of a run: a cache that nothing trims,
  a buffer that grows and never shrinks.
- State kept for every pixel or every path that is wider than its values
  need.
- An allocation that the device does not count, so that its figures say less
  than it holds.
- A great many small allocations in the sync, where one block serves.
- On a GPU, memory held between frames that the next frame does not use.
- An allocation that fails: say whether the code returns an error or goes on.

**Proof.**

- The memory figures of a run's report (*The CPU and memory under a phase*
  in `apps/umbra/diagnostics.md`).
- The benchmarks of `bench/`: each micro case reports its memory
  allocations per iteration, and the macro `commit` case the bytes that the
  devices hold after the last commit.
- `python3 -m forge check --preset asan --filter <regex>`, for a leak.

## Concurrency

**Question.** Is every value that two threads share safe, in every order in
which the threads can run?

**Applies to.** `device/pipeline`, `device/cpu`, `device/gpu`, `network/*`,
`coordinator/run`, `base/thread`, `base/diagnostic`, and
`render/frontend/session` and `commit`.

**umbra's standard.**

- **Thread safety** and **Interrupted system calls** in `CONTRIBUTING.md`.
- *Threads* in `docs/architecture.md`: which threads exist, what each does,
  and what waits for what.
- ADRs 0001, 0033, 0086 and 0093.

**Tools already check.**

- Clang's Thread Safety Analysis is an error: a guarded field read without
  its lock does not compile, and neither do two locks of one class or header
  taken out of their declared order.
- The `tsan` preset reports a data race, and two locks taken in both orders,
  on the paths that the tests take.

**Thread safety** says where those two stop, and so where review starts:

- the analysis reads one function at a time, so it does not check a call
  that takes another lock inside;
- an access through the no-thread-safety-analysis macro is not checked;
- ThreadSanitizer sees only the orders that the tests run.

**Take stock of.** Every value that two threads share: the state, who writes it, who
reads it, and what protects it. Then the locks, with the order in which a
thread takes two of them.

**Look for.**

- Two locks of two files, whose order only a comment states: follow every
  path that takes both.
- A callback called while a lock is held.
- A field read without its lock, with a comment that says why it is sound:
  check the comment's argument.
- A function with the no-thread-safety-analysis macro that does more than the
  one access it exists for.
- A check of an atomic and then an act on it, with a gap between the two.
- Two atomics that must change together.
- A wait on a condition with no test of the condition, or a wake-up that can
  come before the wait.
- An object destroyed while another thread still holds a reference to it.
- A thread started before its object is whole.
- A shutdown: on a cancel, a suspend or a peer that hangs, find who wakes
  each thread that waits.
- A signal handler that does more than a signal handler may.
- A thread of the pool that waits for a disk, a network or a device.
  *Threads* says that the threads that wait are not the pool's.

**Proof.**

- `python3 -m forge check --preset tsan --filter <regex>`, and
  `--preset rtsan` for a wait on the hot path.
- An interleaving written step by step: thread A does this, thread B does
  that, and then the state is wrong. That is the failure scenario, and it
  makes the finding *verified*. Without one, a race is *suspected*.
