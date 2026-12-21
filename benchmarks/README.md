# Benchmarks

This document says how umbra's benchmarks are laid out, run, compared and
kept as a baseline. The benchmarks are informative only, with no threshold
and no gate. [CONTRIBUTING.md](../CONTRIBUTING.md#benchmarks) holds that
policy.

- The benchmarks have one directory per module, mirroring `src/` as
  `tests/` does. Each module has one executable, in `bin/` of the build
  tree, named by its path: `umbra_network_transport_benchmarks`,
  `umbra_render_frontend_session_benchmarks`,
  `umbra_device_pipeline_benchmarks`, `umbra_device_cpu_benchmarks` and,
  with the GPU module, `umbra_device_gpu_benchmarks`.
- `UMBRA_BENCHMARKS` builds them. The debug and release presets keep it on,
  so that the benchmarks keep compiling. The asan, tsan, rtsan, coverage
  and fuzz presets turn it off. Numbers count only from the release preset.
- A case times a public seam, as a test does. It leaves the hot path as it
  is (docs/adr/0003-no-allocations-on-the-hot-path.md). The case allocates
  and commits before its timed loop, and times around `Commit`, `Render` or
  `TakeFilms`. Its file opens with a description that says what it measures
  and why that stands for a real render.
- Three files give the cases what they share:
  - `benchmarks/fixtures/scenes.h` (`umbra::fixtures`) builds seeded
    synthetic scenes, each a change set with a camera: a plane, a cloud of
    triangles and an instanced cloud.
  - `benchmarks/fixtures/films.h` lays out the films a merge case folds
    together, 1080p to 8K with 1 or 4 vars. It reports a merge's rate as a
    share of a memcpy of the same films, the merge's roofline.
  - `benchmarks/micro.h` (`umbra::bench`) gives a case the micro defaults,
    with `BENCHMARK(BM_Case)->Apply(bench::Micro)`. The defaults add an
    `iqr` aggregate beside the mean, median, standard deviation and
    coefficient of variation.
- Every run warms each case up for 0.5 s and repeats it 5 times. It
  interleaves the repetitions in a random order. A flag on the command line
  overrides each default.
- A run's context is the header of the console output, and the `context`
  object of `--benchmark_format=json`. It records:
  - umbra's version, commit and build type, and the integrator;
  - the CPU, NUMA nodes and frequency governor;
  - the GPUs and their driver;
  - the transparent huge page mode;
  - the file system of `build/bench/tmp/`, where the cases that write files
    write them.
- Each case also reports its allocations per iteration
  (`allocs_per_iter`), counted on every thread. `bench::AllocationCount`
  counts those of one piece of a case's work.
- A case whose buffers do not fit in half the available memory is skipped
  with a message, never failed (`fixtures::Affordable`). An example is an
  8K merge of dozens of films.
- `benchmarks/device/pipeline/render_throughput.h` holds the `BM_Render`
  cases that the CPU and the GPU devices share. They time `Device::Render`
  of the plane and the cloud, committed once, over windows, passes and vars.
  They report samples per second, the devices' occupancy and their time
  waiting for work. They also report rays per second, in all and by kind:
  camera, bounce and shadow rays
  (`include/umbra/contract/pass/ray_counts.h`). Their warm-up of 1 s covers the OptiX JIT.
  `umbra_device_gpu_benchmarks` skips them without a usable GPU.
- `BM_Render/combined` (`benchmarks/device/gpu/module_benchmark.cc`) renders
  the same cases on the first GPU and the CPU device of NUMA node 0 at once.
  The two take the passes from one `PassCounter`, each on a host thread of
  its own. The case reports each device's share of the passes and its time
  waiting. Set against `BM_Render` of each device alone, it shows whether
  the CPU pays for itself beside the GPU. The threshold of the
  `device-share` hint comes from it
  (`src/contract/metric/device_hints.cc`).
- `BM_RenderTiles` (`benchmarks/device/cpu/cpu_device_benchmark.cc`) runs in
  the full suite only. It is `BM_Render` of a CPU device with tiles of 8,
  16, 32 and 64 pixels a side, at 1080p and 4K. `kTileSize` is set from it,
  on a machine with nothing else running.
- `BM_PassTail` (`benchmarks/device/pipeline/device_benchmark.cc`) times the
  tail of a product's passes:
  - It simulates 2 to 64 devices of different speeds, as threads that sleep
    for each batch.
  - The devices take a product's passes from one `PassCounter`, in batches
    of a fixed size and in batches sized as a render's.
  - The case reports the devices' occupancy: the share of the product's
    wall time the devices spent on batches. The tail, the devices waiting
    for the last batches, lowers it.

  Occupancy is a ratio of times, so it stays stable on a shared CI runner.

```sh
cmake --build build/release
build/release/bin/umbra_device_pipeline_benchmarks --benchmark_format=json
```

Add a case to the file of its module's source (`cpu_device_benchmark.cc`
for `src/device/cpu/cpu_device.cc`). Or add a new file, listed in the
directory's `CMakeLists.txt`.

`python3 -m forge bench` builds the release preset and runs the benchmark
executables. It files every case of the run in
`build/bench/results/<date>-<commit>-<machine>.json`:

- `--suite` chooses the suite:
  - `--suite quick`, the default, keeps the defaults;
  - `--suite full` repeats each case 10 times, and adds the larger sizes,
    which a case registers only when `bench::FullSuite()` holds;
  - `--suite smoke` runs every quick case once, without warm-up, to catch a
    case that crashes.

  The suite reaches the cases as the environment variable
  `UMBRA_BENCH_SUITE`.
- Other options choose the cases:
  - `--label gpu` runs only the cases that need a GPU
    (`umbra_device_gpu_benchmarks`), which are otherwise left out;
  - `--tier micro` runs only the Google Benchmark cases;
  - `--tier macro` runs only the macro cases, below;
  - `--filter REGEX` runs only the cases whose name matches.
- The machine is a hash of the CPU's model, its cores, the GPUs and the
  architecture the build targets. So the runs of two machines, or of
  x86-64 and arm64, never mix. The command refuses a build type other than
  Release. It warns about a CPU frequency governor other than
  `performance`.
- A results file keeps the run's suite, label and context. For each case it
  keeps:
  - its executable;
  - the time of an iteration in each repetition, their median and
    quartiles;
  - the median of each counter.

The macro cases (`forge/bench_macro.py`) render whole scenes with
`umbra render`. They read the phases' figures from its
`stats.<frame>.json` files (docs/adr/0023-phases-are-timed-and-reported.md),
and add no timer.

- `forge/bench_scenes.py` generates the scenes, seeded, into
  `build/bench/scenes/`:
  - `cloud`, a million triangles of one mesh;
  - `forest`, ten thousand instanced trees;
  - `subdiv`, Catmull-Clark tori, diced in the sync;
  - `animated`, 8 frames of moving transforms and points;
  - `cornell_box`, `examples/cornell_box.usda` as a sublayer.

  Each scene has three settings: `/Render/bench`, which the phases' cases
  render, `/Render/open` and `/Render/denoise`. The generator writes each
  scene as `.usda`, and OpenUSD's `usdcat` converts it to `.usdc`. A scene
  is made again only when the generator or its parameters change.
  `BM_SessionOpen` (`benchmarks/render/frontend/session/`) opens the same
  scenes in one process. It times their load and sync without umbra's
  start-up.
- Production scenes come only from the paths in `UMBRA_BENCH_SCENES`,
  separated by `:`. Each path is a USD file or a directory of them. They
  render with their own settings and frames. They are never fetched or
  committed.
- Each scene renders once, and its figures are dropped. It then renders 3
  times (quick) or 7 (full). Smoke renders it once. It renders on the CPU
  devices, in a run directory under `build/bench/tmp/`, deleted after it.
- A scene's cases are `macro/<scene>/cpu/<phase>`
  (`macro/external/<scene>/...` for a production scene). The phases are
  `load`, `sync`, `commit`, `render`, `denoise` (when a product denoises),
  `write` and `frame`. Each case is the phase's seconds summed over the
  frames of a run. The counters are:
  - the millions of triangles per second of the sync and the commit;
  - the bytes the devices hold after the last commit;
  - the time blocked on IO, and the major faults, of the load and the
    writes;
  - the peak RSS.
- The denoise's cases render frames 1 to 5 of `/Render/denoise` of the
  Cornell box and the forest. They render 1920 x 1080 (1536 x 1536 for the
  box) at 1 sample per pixel, denoised on the CPU:
  - `macro/<scene>/cpu/denoise/cold` is the first frame's denoise, which
    sets the denoiser up;
  - `.../denoise/warm` is the mean of the later frames' denoises, with the
    millions of pixels denoised per second.
- A scene of several frames also has a `steady` case. It is the seconds a
  frame takes after the first: from the first frame's end to the last's
  (`end_seconds` of the report). It also reports the devices' occupancy:
  the seconds they rendered over the devices times that wall time.
- Without a label, `animated` also renders on a cluster on this machine,
  as `macro/animated/cluster/...` (`forge/bench_cluster.py`):
  - a coordinator node with no render node of its own (`--devices=none`);
  - four render nodes (`umbra join`), each on a CPU device pinned to a CPU
    set of its own.

  The cluster runs in a network namespace of its own
  (`forge/cluster_network.py`), with a veth pair for mDNS. That needs
  unprivileged user namespaces, or CAP_SYS_ADMIN and CAP_NET_ADMIN as root.

`python3 -m forge bench --compare BASE NEW` compares two runs:

1. Each run is a results file or a commit. For a commit, it takes the
   newest results file, smoke runs left out. For the base, it prefers a
   file of the new run's machine, suite and label.
2. It matches the cases by machine, executable and name. The CPU's and the
   GPU's executables register the same names.
3. It prints the two medians, their ratio (none against a median of 0) and
   the two interquartile ranges.
4. It prints a verdict. A case is within noise when the IQR bands overlap,
   or the medians differ by less than 2 %. Otherwise it is faster or
   slower.

`--markdown FILE` also appends the table to FILE, such as a CI job's
summary. The command exits 0 whatever the verdicts, and 1 only when a run
cannot be read. `forge clean` keeps the results. `forge clean --all`
removes them with the build trees.

CI's `bench-umbra` job runs in the `nightly` and `release` profiles (see
[Continuous integration](../docs/maintaining.md#continuous-integration)).
Those are the nightly run on `develop`, a release or hotfix pull request
into `main`, and the dispatched runs of both profiles. It runs on no pull
request into `develop` and on no push. So the history of `develop` holds
at most one point per day. The job runs these steps:

1. It runs the smoke suite, which catches a case that crashes.
2. It runs the quick suite.
3. It keeps `build/bench/results/` as the `bench-results` artifact of the
   run for 90 days. That artifact is the history.
4. `forge bench --baseline` downloads the results of the last successful
   nightly runs on `develop`, newest first. It stops at one that ran on the
   same machine and suite, since GitHub's runners are not all one. Else it
   takes the newest.
5. `forge bench --compare` writes the table against that baseline to the
   job's summary.

The job fails only when a case or the build does, never on a slower number.
The cases that need a GPU never run in CI.

`umbra_network_transport_benchmarks` times the cluster's transfers in one
process, in memory and over TCP on the loopback. It times a connection's
throughput and round trip for messages of 64 B to 1 MiB, the largest a
message carries. Its loopback cases are named and labeled `loopback`. No
packet leaves the machine, so they time the kernel's TCP path, not a
network. To measure a real link, render on two machines with umbra itself:

1. On the coordinator node, `umbra render scene.usda --cluster=bench
   --devices=none`, so that every pass is the render node's and every byte
   crosses the link.
2. On the render node, `umbra join --cluster=bench`, on the same
   network.
3. Read the `stats.<frame>.json` files in the run directory. Under
   `render_nodes[]`, `received_bytes` gives the films' bytes.
   `film_wait_seconds` gives the time the render node's devices waited for
   a film still being sent, with no pass at hand, which a faster link
   shortens. `aside_wait_seconds` gives the same wait for devices that
   stepped aside, which the faster devices fill. Note both
   machines and the link (`ethtool <interface>`) beside the numbers.

## Profiling a device

The cases time a device from the host. What the GPU and the memory did
meanwhile is measured with Nsight Systems and perf, outside the code.
Profile the release build, one case at a time, with `--benchmark_filter`.

Nsight Systems (`nsys`) traces the CUDA calls and launches, and samples the
GPU's own counters. It is not in the deps image: install it from NVIDIA on
the machine of the GPU.

```sh
nsys profile --trace=cuda,osrt --gpu-metrics-devices=all \
  --output=render build/release/bin/umbra_device_gpu_benchmarks \
  --benchmark_filter='BM_Render/combined/cloud/window:1080' \
  --benchmark_repetitions=1
nsys stats --report cuda_gpu_kern_sum,cuda_api_sum render.nsys-rep
```

- The GPU metrics give the SMs' active share and the DRAM's read and write
  bandwidth over time. The timeline of `nsys-ui render.nsys-rep` shows them
  under the GPU. The GPU's utilization is the SMs' active share, not
  `nvidia-smi`'s, which counts any kernel running as busy.
- `cuda_gpu_kern_sum` gives the time of each stage's launch.
  `cuda_api_sum` gives the host's time in `cudaStreamSynchronize`, the
  device's wait for each batch.
- The GPU metrics need the driver's profiling counters. Without root, they
  need the driver loaded with `NVreg_RestrictProfilingToAdminUsers=0`. A
  container needs the GPU's profiling capability as well.

perf samples the CPU device's threads, and counts what they did:

```sh
perf stat -e task-clock,cycles:u,instructions:u,cache-misses:u \
  build/release/bin/umbra_device_cpu_benchmarks \
  --benchmark_filter='BM_Render/cloud/window:512'
perf record -e cycles:u --call-graph dwarf --user-callchains \
  build/release/bin/umbra_device_cpu_benchmarks \
  --benchmark_filter='BM_Render/cloud/window:512'
perf report --no-children
```

- `kernel.perf_event_paranoid` decides what a user may count. At 2, a user
  counts and samples only the user space of its own processes: the `:u`
  events above. At 1, the kernel's side too. At 0 or below, the whole
  machine.
- The machine's memory bandwidth comes from the counters of its memory
  controllers: the uncore of an Intel CPU, the data fabric of an AMD one.
  They count the whole machine, so they need `perf_event_paranoid` at 0 or
  below, or root. `perf list metricgroups` names the metrics the CPU has.
  `perf stat -a -M <metric>` reads one over the run.
- A GPU's host thread that spins shows in the case's CPU time. With
  `cudaDeviceScheduleBlockingSync`, the GPU's `BM_Render` takes a fraction
  of its wall time on the CPU. Without it, both times are about equal.
