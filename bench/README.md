# Benchmarks

A benchmark times a piece of umbra, to tell whether a change makes it faster
or slower. This document says what the benchmarks time, how to run them, how
to compare two runs, and how CI keeps their history.

The benchmarks only inform. No number has a threshold, and a slower one
fails nothing. [CONTRIBUTING.md](../CONTRIBUTING.md#benchmarks) holds that
policy.

There are two tiers:

- The **micro** cases time one piece of the code, such as a commit or the
  render of one image. They use Google Benchmark, and are in this directory.
- The **macro** cases time whole renders of `umbra`, from the start of the
  process to its end. They are in `forge/bench_macro.py`.

`python3 -m forge bench` runs both, and files their numbers.

## Running the benchmarks

`python3 -m forge bench` builds the release preset and runs the benchmarks.
It files every case of the run in
`build/bench/results/<date>-<commit>-<machine>.json`.

`--suite` chooses how much to run:

| Suite | Micro cases | Macro cases |
|---|---|---|
| `quick`, the default | each case 5 times | each scene 3 times, after one render that does not count |
| `full` | each case 10 times, with larger sizes too | each scene 7 times, after one render that does not count |
| `smoke` | each quick case once, without warm-up | each scene once |

The smoke suite finds a case that crashes. Its numbers mean nothing. The
suite reaches the cases as the environment variable `UMBRA_BENCH_SUITE`. A
case registers its larger sizes only when `bench::FullSuite()` holds.

Other options choose the cases:

- `--tier micro` runs only the micro cases, and `--tier macro` only the macro
  cases.
- `--label gpu` runs only the cases that need a GPU
  (`umbra_device_gpu_benchmarks`). Without it, they are left out. The macro
  cases need no GPU, so it leaves them out.
- `--filter REGEX` runs only the cases whose name matches.

**The machine.** Times of two machines cannot be compared. So the results
file is named after the machine: a hash of the CPU's model, its cores, the
GPUs and the architecture that the build targets. The runs of two machines,
or of x86-64 and arm64, never mix.

**What makes a number count.** Only the numbers of the release preset count.
The command refuses a build type other than Release. It also warns about a
CPU frequency governor other than `performance`. The governor is the part of
Linux that chooses the speed of the CPU's clock, and any other may slow the
clock down between two timings.

**The results file** keeps the run's suite, label and context. For each case
it keeps:

- its executable;
- the time of an iteration in each repetition, with their median and
  quartiles ([below](#how-a-micro-case-is-timed));
- the median of each counter, a figure that the case reports beside its time.

`forge clean` keeps the results. `forge clean --all` removes them with the
build trees.

To run one executable by hand:

```sh
cmake --build build/release
build/release/bin/umbra_device_pipeline_benchmarks --benchmark_format=json
```

## Comparing two runs

`python3 -m forge bench --compare BASE NEW` says, case by case, whether NEW is
faster or slower than BASE:

1. Each run is a results file or a commit. For a commit, the command takes the
   newest results file, smoke runs left out. For the base, it prefers a file
   of the new run's machine, suite and label.
2. It matches the cases by machine, executable and name. The executable
   counts because those of the CPU and of the GPU register the same names.
3. For each case it prints the two medians, their ratio (none against a
   median of 0), and the two interquartile ranges.
4. It prints a verdict.

The same code never takes the same time twice, so a small difference may be
chance. The interquartile range, or IQR, says how far apart the timings of
one run lie. It is the width of their middle half, and the IQR band is where
that half lies (`bench/micro.h` explains both). A case is within noise
when the IQR bands of the two runs overlap, or when the medians differ by
less than 2 %. Otherwise it is faster or slower.

`--markdown FILE` also appends the table to FILE, such as a CI job's
summary. The command exits 0 whatever the verdicts, and 1 only when a run
cannot be read.

## How a micro case is timed

A case does its work in a loop. One turn is an iteration. A repetition is one
timing: it runs enough iterations to time them well, and gives the time per
iteration.

- Each case first runs for 0.5 s without being timed, its warm-up. It then
  has 5 repetitions. The repetitions of all the cases run in a random order,
  so that a machine that slows down as it warms up slows every case alike. A
  flag on the command line overrides each default.
- Each case reports the mean, median, standard deviation and coefficient of
  variation of its repetitions, and their IQR (`iqr`).
- Each case reports its memory allocations per iteration
  (`allocs_per_iter`), counted on every thread. `bench::AllocationCount`
  counts those of one piece of a case's work.
- A case whose buffers do not fit in half the available memory is skipped
  with a message, never failed (`fixtures::Affordable`). An example is a
  merge of dozens of films at 8K.

Each run records its context: what the machine and the build were. The
context is the header of the console output, and the `context` object of
`--benchmark_format=json`. `bench/main.cc` explains each entry:

- umbra's version, commit and build type, and the integrator, the code that
  says what a sample computes;
- the CPU, its NUMA nodes and its frequency governor;
- the GPUs and their driver;
- the transparent huge page mode, which says whether Linux gives large blocks
  of memory in large pages;
- the file system of `build/bench/tmp/`, where the cases that write files
  write them.

## The micro cases

There is one directory per module, as in `src/` and `tests/`. Each has one
executable, in `bin/` of the build tree, named by its path:

| Executable | What its cases time |
|---|---|
| `umbra_network_transport_benchmarks` | messages between two machines of a cluster |
| `umbra_network_service_benchmarks` | a render node's heartbeats while its films cross a slow link, and what a partial film costs the coordinator node |
| `umbra_render_backend_guiding_benchmarks` | reading a guiding field, against Open PGL's own code |
| `umbra_render_frontend_session_benchmarks` | opening a scene and its first sync |
| `umbra_device_pipeline_benchmarks` | the merge of the devices' films, and how devices share the work |
| `umbra_device_cpu_benchmarks` | the commits and renders of a CPU device |
| `umbra_device_gpu_benchmarks` | the same of a GPU device, built only with the GPU module |

`UMBRA_BENCHMARKS` builds them. The debug and release presets keep it on, so
that the benchmarks keep compiling. The asan, tsan, rtsan, coverage and fuzz
presets turn it off.

Some cases need a word here. Their files explain the rest:

- **`BM_Render`** times how many samples per second a device renders. The CPU
  and the GPU devices share its cases
  (`bench/device/pipeline/render_throughput.h`). They render two scenes,
  the plane and the cloud, each committed once, over several image sizes,
  passes and render vars. They report the samples and the rays per second, in
  all and by kind: camera, bounce and shadow rays
  (`include/umbra/contract/pass/ray_counts.h`). They also report the device's
  occupancy, the share of the time that it spent on batches, and its time
  outside them. A warm-up of 1 s keeps the compilation of the GPU's
  programs by OptiX out of the times. Without a usable GPU, the GPU's cases
  are skipped.
- **`BM_RenderImageTiles`** (`bench/device/cpu/cpu_device_benchmark.cc`)
  runs in the full suite only. It is `BM_Render` of a CPU device with image
  tiles of 8, 16, 32 and 64 pixels a side, at 1080p and 4K. An image tile is the
  square of pixels that one thread renders before it takes another.
  `kImageTileSize` is set from this case, on a machine with nothing else
  running.
- **`BM_RenderGuided`** (`bench/device/cpu/cpu_device_benchmark.cc`) is
  `BM_Render` of a CPU device that holds a guiding field, trained by Open PGL
  on samples over the scene. Its rate against `BM_Render`'s is what guiding
  costs a sample.
- **`BM_HeartbeatDelay`**
  (`bench/network/service/render_node_benchmark.cc`) measures how late a
  render node's heartbeats reach its coordinator node while partial films fill
  the connection. A heartbeat waits behind every byte that the socket's send
  buffer holds, so the slower the link, the later it comes. The case runs the
  real render node, `ServeRun`, against a coordinator node that it plays. The
  render node sends films of 41 MB back to back, and heartbeats every second.
  Both ends are in one process, linked over the loopback through a relay that
  plays the link (`bench/network/service/link_emulator.h`): 100 Mbit/s,
  1 Gbit/s and 10 Gbit/s, each with a round trip of 0.2 ms and of 5 ms. So the
  case needs no right to change the network. Each repetition is one session of
  10 s of films, 20 s in the full suite, and takes about twice that with its
  start and its end. It reports, in milliseconds, the
  median, the 99th percentile and the largest of two figures: the heartbeats'
  delay, from the moment one is made to the moment it is read, and the gap
  between two heartbeats read. It also reports the longest silence between
  any two messages, which is what `kSilence` is held against, the films' rate,
  and the largest send buffer that the machine allows a connection. At
  10 Gbit/s the render node merges each film more slowly than the link
  carries it, so the films' rate falls below the link's, and the send buffer
  is seldom full. The counter shows it.
- **`BM_PartialFilm`** (`bench/network/service/film_benchmark.cc`) measures
  what one partial film costs the coordinator node, from the render node's
  first message until the film is folded whole. The film interval T follows
  from that cost (`include/umbra/coordinator/run/film_interval.h`). Each case
  is a run of 2, 8 or 16 render nodes, and its film holds one of that many
  equal zones of a 4K image of 48 bytes per pixel. The film crosses a played
  link of 1 Gbit/s as `FilmSender` sends it, and a `ProductFilm` folds its
  chunks as they arrive. The case reports the film's megabytes, the part of
  the cost spent in the fold, and T. The film holds the image tiles of its
  zone alone, so its bytes and its cost fall as the render nodes grow in
  number.

### What the cases share

- `bench/fixtures/scenes.h` (`umbra::fixtures`) builds three synthetic
  scenes from a seed, the same on every run: a plane, a cloud of triangles and
  an instanced cloud. Each comes as a change set, with a light and a camera.
- `bench/fixtures/films.h` lays out the films that a merge case folds
  together, 1080p to 8K with 1 or 4 render vars. It reports a merge's rate as
  a share of the rate of a plain copy of the same films. That is the merge's
  roofline: about as fast as the memory allows.
- `bench/micro.h` (`umbra::bench`) gives a case the `iqr`, with
  `BENCHMARK(BM_Case)->Apply(bench::Micro)`.

### Adding a case

Add it to the file of its module's source, such as `cpu_device_benchmark.cc`
for `src/device/cpu/cpu_device.cc`. Or add a new file, listed in the
directory's `CMakeLists.txt`.

- A case times a public function of its module, as a test does.
- It never changes the hot path, the code that a device repeats for every
  sample ([ADR 0003](../docs/adr/0003-no-allocations-on-the-hot-path.md)). It
  allocates and commits before its timed loop, and times around `Commit`,
  `Render` or `TakeFilms`.
- Its file opens with a description that says what it measures, and why that
  stands for a real render.

## The macro cases

A macro case times one phase of a render of a whole scene
(`forge/bench_macro.py`). It adds no timer. Every render writes what each
phase took into `stats.<frame>.json`, one file per frame
([ADR 0023](../docs/adr/0023-phases-are-timed-and-reported.md)), and the case
reads those files. So it measures what a user's render reports.

### The scenes

`forge/bench_scenes.py` generates five scenes into `build/bench/scenes/`, the
same on every run:

| Scene | What it holds |
|---|---|
| `cloud` | a million triangles in one mesh |
| `forest` | ten thousand instanced trees |
| `subdiv` | Catmull-Clark tori, smooth surfaces that the sync dices into triangles |
| `animated` | 8 frames of moving transforms and points |
| `cornell_box` | `examples/cornell_box.usda`, as a sublayer |

Each has three settings. The cases of the phases render `/Render/bench`.
`/Render/denoise` holds the color, the albedo and the normal that `umbra
denoise` reads, at 1920 x 1080 (1536 x 1536 for the box). `BM_SessionOpen`
(`bench/render/frontend/session/`) opens the first four with
`/Render/open`. It is a micro case that times their load and sync in one
process, without umbra's start-up.

The generator writes each scene as `.usda`, and OpenUSD's `usdcat` converts it
to `.usdc`. A scene is made again only when the generator or its parameters
change.

You can add production scenes of your own. Name them in `UMBRA_BENCH_SCENES`,
as paths separated by `:`. Each path is a USD file or a directory of them. They
render with their own settings and frames. They are never fetched or committed.

### The cases

Each scene renders on the CPU devices, in a run directory under
`build/bench/tmp/` that is deleted after it. The first render only gets the
machine ready, and its figures are dropped. Smoke keeps its one render.

A scene's cases are `macro/<scene>/cpu/<phase>`, or
`macro/external/<scene>/cpu/<phase>` for a production scene. Each is the
seconds of the phase, summed over the frames of a render:

| Phase | What it is | What else the case reports |
|---|---|---|
| `load` | opening the scene's files | the bytes of the layers, the prims, the bytes read, the time blocked on IO and the major faults |
| `sync` | bringing a frame of the scene into umbra | the triangles, and the millions of them per second |
| `commit` | bringing it to the devices | the millions of triangles per second, and the bytes that the devices hold after the last commit |
| `render` | from a frame's first pass handed out to its last pass folded | |
| `write` | writing the images | the bytes, the time blocked on IO and the major faults |
| `frame` | the whole frames | the frames, and the peak RSS, the most memory the process held |

A major fault is a read of memory that Linux first had to fetch from the disk.

**The denoise** has cases of its own, on the Cornell box and the forest. They
render frames 1 to 5 of `/Render/denoise`, at 1920 x 1080 (1536 x 1536 for the
box) and 1 sample per pixel. Then `umbra denoise` denoises them on the CPU, and
the cases read the time of each frame from its `stats.denoise.json`: the read of
the frame's file, its denoise and the write of its layer.

- `macro/<scene>/cpu/denoise/cold` is the denoise of the first frame, which
  also sets the denoiser up;
- `.../denoise/warm` is the mean of the later frames' denoises.

Both report the millions of pixels denoised per second.

**The steady state.** A scene of several frames also has a `steady` case: the
seconds per frame after the first. That is the time from the first frame's end
to the last's (`end_seconds` of the report), over the number of frames that
end in it. The case also reports the devices' occupancy: the seconds that they
rendered, over the devices times that wall time.

**The cluster.** Without a label, `animated` also renders on a cluster on this
machine, as `macro/animated/cluster/...` (`forge/bench_cluster.py`):

- a coordinator node with no render node of its own (`--devices=none,cpu`);
- four render nodes (`umbra join`), each on a CPU device pinned to CPUs of its
  own. On a machine of fewer than four CPUs, there are as many as CPUs.

The render nodes find the coordinator node by mDNS, which needs a network
interface other than the loopback. So that the host's network stays as it is,
the cluster runs in a network namespace, a network of its own inside Linux,
with a pair of virtual interfaces (`forge/cluster_network.py`). That needs
unprivileged user namespaces, or CAP_SYS_ADMIN and CAP_NET_ADMIN as root.

## The history in CI

CI's `bench-umbra` job runs in the `nightly` and `release` profiles (see
[Continuous integration](../docs/maintaining.md#continuous-integration)).
Those are the nightly run on `develop`, a release or hotfix pull request into
`main`, and the dispatched runs of both profiles. It runs on no pull request
into `develop` and on no push. So the history of `develop` gains one point
per nightly run, and one per run dispatched on it. The job runs these steps:

1. It runs the smoke suite, which finds a case that crashes.
2. It runs the quick suite.
3. It keeps `build/bench/results/` as the `bench-results` artifact of the run
   for 90 days. Those artifacts are the history.
4. `forge bench --baseline` finds the run to compare with. It downloads the
   results of the last successful nightly runs on `develop`, newest first, and
   stops at one of the same machine and suite. GitHub's runners are not all
   one machine. When none of the last 20 matches, it takes the newest.
5. `forge bench --compare` writes the table against that run to the job's
   summary.

The job fails only when a case or the build does, never on a slower number.
The cases that need a GPU never run in CI.

## Measuring a real network

`umbra_network_transport_benchmarks` times the cluster's messages in one
process, in memory and over TCP on the loopback. It times how many bytes per
second a connection carries, and how long a message takes there and back. The
messages have 64 B to 1 MiB, the largest that one carries. Its loopback cases
are named and labeled `loopback`. No packet leaves the machine, so they time
Linux's TCP code, not a network. `umbra_network_service_benchmarks` plays a
slower link in the process, with a fixed rate and round trip
([above](#the-micro-cases)). It shows how the connection behaves on such a
link, but not how a real network loses and reorders packets. To measure a real
link, render on two machines with umbra itself:

1. On the coordinator node, run `umbra render scene.usda --cluster=bench
   --devices=none,cpu`. Every pass is then the render node's, and every byte
   crosses the link. The scene must not turn path guiding on: such a run has
   no render node of its own to learn on, and fails.
2. On the render node, run `umbra join --cluster=bench`, on the same network.
3. Read the `stats.<frame>.json` files in the run directory. Each render node
   has an entry under `render_nodes[]`:
   - `received_bytes` is what the coordinator node received from it, most of
     it films.
   - `film_wait_seconds` is the time that its devices waited while a film was
     being sent, with no pass at hand. A faster link shortens it.

Note both machines and the link (`ethtool <interface>`) beside the numbers.

## Profiling a device

A case says how long a device took. A profiler says why: what the GPU, the
cores and the memory did meanwhile. Nsight Systems does it for a GPU, and perf
for the CPU, both from outside umbra's code. Profile the release build, one
case at a time, with `--benchmark_filter`.

### A GPU

Nsight Systems (`nsys`) traces the CUDA calls and launches, and samples the
GPU's own counters. It is not in the deps image: install it from NVIDIA on
the machine of the GPU.

```sh
UMBRA_BENCH_SUITE=full \
  nsys profile --trace=cuda,osrt --gpu-metrics-devices=all \
  --output=render build/release/bin/umbra_device_gpu_benchmarks \
  --benchmark_filter='BM_Render/cloud/window:1080' \
  --benchmark_repetitions=1
nsys stats --report cuda_gpu_kern_sum,cuda_api_sum render.nsys-rep
```

The full suite has the 1080p cases, so the command sets it.

- The GPU metrics give two things over time: the share of the SMs, the GPU's
  processors, that are active, and the bytes per second that the DRAM, its
  memory, reads and writes. The timeline of `nsys-ui render.nsys-rep` shows
  them under the GPU. The SMs' active share says how busy the GPU is.
  `nvidia-smi` does not: it counts the GPU as busy while any program runs on
  it.
- `cuda_gpu_kern_sum` gives the time of each stage of the render on the GPU.
  `cuda_api_sum` gives the host's time in `cudaStreamSynchronize`, where the
  host waits for the GPU to finish each batch.
- The GPU metrics need the driver's profiling counters. Without root, they
  need the driver loaded with `NVreg_RestrictProfilingToAdminUsers=0`. A
  container needs the GPU's profiling capability as well.

### A CPU

perf counts what the CPU device's threads did, such as the clock cycles, the
instructions and the reads that no cache held (`perf stat`). It also looks at
them many times per second, to tell which functions take the time
(`perf record`):

```sh
perf stat -e task-clock,cycles:u,instructions:u,cache-misses:u \
  build/release/bin/umbra_device_cpu_benchmarks \
  --benchmark_filter='BM_Render/cloud/window:512'
perf record -e cycles:u --call-graph dwarf --user-callchains \
  build/release/bin/umbra_device_cpu_benchmarks \
  --benchmark_filter='BM_Render/cloud/window:512'
perf report --no-children
```

- The Linux setting `kernel.perf_event_paranoid` decides what a user may
  count. At 2, it is only what the user's own processes do outside the kernel:
  the `:u` events above. At 1, it is also what the kernel does for them. At 0
  or below, it is the whole machine.
- The machine's memory bandwidth comes from the counters of its memory
  controllers: the uncore of an Intel CPU, the data fabric of an AMD one.
  They count the whole machine, so they need `perf_event_paranoid` at 0 or
  below, or root. `perf list metricgroups` names the metrics the CPU has.
  `perf stat -a -M <metric>` reads one over the run.
- The CPU time of a GPU's case shows how its host thread waits for the GPU.
  umbra sets `cudaDeviceScheduleBlockingSync`, so the thread sleeps, and the
  GPU's `BM_Render` takes a fraction of its wall time on the CPU. A thread that
  asked again and again would use a core, and both times would be about equal.
