# Benchmarks

How umbra's benchmarks are laid out, run, compared and kept as a baseline.
They are informative only, with no threshold and no gate: that policy is in
[CONTRIBUTING.md](../CONTRIBUTING.md#benchmarks).

- One directory per module, mirroring `src/` as `tests/` does, and one
  executable each, in `bin/` of the build tree: `umbra_cluster_benchmarks`,
  `umbra_delegate_benchmarks`,
  `umbra_device_benchmarks` and, with the
  GPU module, `umbra_gpu_benchmarks` (`benchmarks/device/gpu/`).
- `UMBRA_BENCHMARKS` builds them. The debug and release presets keep it on,
  so that they keep compiling; the asan, tsan, rtsan, coverage and fuzz
  presets turn it off. Numbers count only from the release preset.
- A case times a public seam, as a test does, and leaves the hot path as it
  is (docs/adr/0003-no-allocations-on-the-hot-path.md): it allocates and
  commits before its timed loop, and times around `Commit`, `Render` or
  `TakeFilms`. Its file opens with a description that says what it
  measures and why that stands for a real render.
- `benchmarks/fixtures/scenes.h` (`umbra::fixtures`) builds seeded
  synthetic scenes, each a change set with a camera: a plane, a cloud of
  triangles and an instanced cloud. `benchmarks/fixtures/films.h` lays out
  the films a merge case folds together, 1080p to 8K with 1 or 4 vars, and
  reports a merge's rate as a share of a memcpy of the same films, its
  roofline. `benchmarks/micro.h` (`umbra::bench`) gives a case the micro
  defaults, with `BENCHMARK(BM_Case)->Apply(bench::Micro)`: an `iqr`
  aggregate beside the mean, median, standard deviation and coefficient of
  variation.
- Every run warms each case up for 0.5 s, repeats it 5 times and interleaves
  the repetitions in a random order; a flag on the command line overrides
  each default. Its context, the header of the console output and the
  `context` object of `--benchmark_format=json`, records umbra's version,
  commit and build type, the integrator, the CPU, NUMA nodes and frequency
  governor, the GPUs and their driver, the transparent huge page mode, and
  the file system of `build/bench/tmp/`, where the cases that write files
  write them.
  Each case also reports its allocations per iteration (`allocs_per_iter`),
  counted on every thread; `bench::AllocationCount` counts those of one
  piece of a case's work.
- A case whose buffers do not fit in half the available memory, as an 8K
  merge of dozens of films, is skipped with a message, never failed
  (`fixtures::Affordable`).
- `benchmarks/device/render_throughput.h` holds the `BM_Render` cases the
  CPU and the GPU devices share: `Device::Render` of the plane and the
  cloud, committed once, over windows, passes and vars, in samples per
  second, with a warm-up of 1 s that covers the OptiX JIT.
  `umbra_gpu_benchmarks` skips them without a usable GPU.
- `BM_RenderTiles` (`benchmarks/device/cpu_device_benchmark.cc`), in the full
  suite only, is `BM_Render` of a CPU device with tiles of 8, 16, 32 and 64
  pixels a side, at 1080p and 4K: `kTileSize` is set from it, on a machine
  with nothing else running.
- `BM_PassTail` (`benchmarks/device/device_benchmark.cc`) has 2 to 64
  simulated devices of different speeds, threads that sleep for each
  batch, take a product's passes from one `PassCounter`, in batches of a fixed
  size and in batches sized as a render's, and reports their occupancy: the share of the product's wall time the devices spent on
  batches, which the tail, the devices waiting for the last batches, lowers.
  A ratio of times, it stays stable on a shared CI runner.

```sh
cmake --build build/release
build/release/bin/umbra_device_benchmarks --benchmark_format=json
```

Add a case to the file of its module's source (`cpu_device_benchmark.cc`
for `src/device/cpu/cpu_device.cc`), or a new file listed in the
directory's `CMakeLists.txt`.

`python3 -m forge bench` builds the release preset, runs the benchmark
executables and files every case of the run in
`build/bench/results/<date>-<commit>-<machine>.json`:

- `--suite quick` (the default) keeps the defaults; `--suite full` repeats
  each case 10 times and adds the larger sizes, which a case registers only
  when `bench::FullSuite()` holds; `--suite smoke` runs every quick case
  once, without warm-up, to catch a case that crashes. The suite reaches the
  cases as the environment variable `UMBRA_BENCH_SUITE`.
- `--label gpu` runs only the cases that need a GPU
  (`umbra_gpu_benchmarks`, and the macro renders on the GPUs), which are
  otherwise left out; `--tier micro` only the Google Benchmark cases;
  `--tier macro` only the macro cases, below; `--filter REGEX` only the
  cases whose name matches.
- The machine is a hash of the CPU's model, its cores, the GPUs and the
  architecture the build targets, so that the runs of two machines, or of
  x86-64 and arm64, never mix. A build type other than Release is refused,
  and a CPU frequency governor other than `performance` is warned about.
- A results file keeps, per case, its executable, the time of an iteration
  in each repetition, their median and quartiles, and the median of each
  counter, beside the run's suite, label and context.

The macro cases (`forge/bench_macro.py`) render whole scenes with
`umbra render` and read the phases' figures from its
`stats.<frame>.json` files (docs/adr/0023-phases-are-timed-and-reported.md);
they add no timer.

- The scenes are generated by `forge/bench_scenes.py`, seeded, into
  `build/bench/scenes/`: `cloud` (a million triangles of one mesh),
  `forest` (ten thousand instanced trees), `subdiv` (Catmull-Clark tori,
  diced in the sync), `animated` (8 frames of moving transforms and
  points) and `cornell_box` (`examples/cornell_box.usda` as a sublayer).
  Each has the settings `/Render/bench`, which the phases' cases render,
  `/Render/open` and `/Render/denoise`. Each is written as `.usda` and converted by OpenUSD's `usdcat`
  to `.usdc`, and made again only when the generator or its parameters
  change. `BM_SessionOpen` (`benchmarks/delegate/`) opens the same scenes
  in one process, to time their load and sync without umbra's start-up.
- Production scenes come only from the paths in `UMBRA_BENCH_SCENES`,
  separated by `:`, each a USD file or a directory of them, rendered with
  their own settings and frames. They are never fetched or committed.
- Each scene renders once, whose figures are dropped, then 3 times (quick)
  or 7 (full); smoke renders it once. It renders on the CPU devices, or on
  the GPUs with `--label gpu`, in a run directory under `build/bench/tmp/`
  deleted after it.
- A scene's cases are `macro/<scene>/<cpu|gpu>/<phase>`
  (`macro/external/<scene>/...` for a production scene): `load`, `sync`,
  `commit`, `render`, `denoise` (when a product denoises),
  `write` and `frame`, each phase's seconds summed over the frames of a
  run. Their counters are the millions of triangles a second of the sync
  and the commit, the bytes the devices hold after the last commit, the
  time blocked on IO and the major faults of the load and the writes, and
  the peak RSS.
- The denoise's cases render frames 1 to 5 of `/Render/denoise` of the
  Cornell box and the forest, 1920 x 1080 (1536 x 1536 for the box) at 1
  sample per pixel, denoised on the CPU, or on the GPU with `--label gpu`:
  `macro/<scene>/<cpu|gpu>/denoise/cold` is the first frame's denoise,
  which sets the denoiser up, and `.../denoise/warm` the mean of the later
  frames', with the millions of pixels denoised a second.
- A scene of several frames also has a `steady` case: the seconds a frame
  takes after the first, from the first frame's end to the last's
  (`end_seconds` of the report), and the devices' occupancy, the seconds
  they rendered over the devices times that wall time.
- Without a label, `animated` also renders on a cluster on this machine,
  as `macro/animated/cluster/...` (`forge/bench_cluster.py`): a
  coordinator with no render node of its own (`--devices=none`) and four
  render nodes (`umbra join`), each on a CPU device pinned to a CPU set of its
  own. It runs in a network namespace of
  its own (`forge/cluster_network.py`), with a veth pair for mDNS, which
  needs unprivileged user namespaces or CAP_SYS_ADMIN and CAP_NET_ADMIN as
  root.

`python3 -m forge bench --compare BASE NEW` compares two runs, each a results
file or a commit, whose newest results file it takes, smoke runs left out,
preferring for the base one of the new run's machine, suite and label. It
matches the cases by machine, executable and name, since the CPU's and the
GPU's executables register the same names, and prints the two medians,
their ratio (none against a median of 0), the two interquartile ranges and
a verdict: within noise when the IQR bands overlap or the medians differ by
less than 2 %, faster or slower otherwise.
`--markdown FILE` also appends the table to FILE, such as a CI job's
summary. It exits 0 whatever the verdicts, and 1 only when a run cannot be
read. `forge clean` keeps the results; `forge clean --all` removes them with
the build trees.

CI's `bench` job runs on every push to `develop` and on dispatched runs,
never on pull requests, and is required by no ruleset. It runs
the smoke suite, which catches a case that crashes, then the quick suite, and keeps `build/bench/results/` as the
`bench-results` artifact of the run for 90 days: that is the history.
`forge bench --baseline` downloads the results of the last successful
`develop` runs, newest first, until one ran on the same machine (GitHub's
runners are not all one), else takes the newest, and `forge bench --compare`
writes the table against it to the job's summary. The job fails only when a
case or the build does, never on a slower number. The cases that
need a GPU never run in CI.

The cluster's transfers are timed in one process, in memory and over TCP on
the loopback: `umbra_cluster_benchmarks` times a connection's throughput and
round trip for messages of 64 B to 1 MiB, the largest a message carries.
Its loopback cases are named and labeled `loopback`: no packet leaves the
machine, so they time the kernel's TCP path, not a network. To measure a
real link, render on two machines with umbra itself:

1. On the coordinator, `umbra render scene.usda --cluster=bench
   --devices=none`, so that every pass is the render node's and every byte
   crosses the link.
2. On the render node, `umbra join --cluster=bench`, on the same
   network.
3. Read the `stats.<frame>.json` files in the run directory:
   `render_nodes[]` gives the
   films' `received_bytes` and the render node's `film_wait_seconds`, the
   time its devices waited for a film still being sent, which a faster
   link shortens. Note both machines and the link (`ethtool <interface>`)
   beside the numbers.
