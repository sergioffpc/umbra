# umbra: messages, reports and diagnostics

What umbra tells of a render, and how to read it: its messages and its log,
the stats report of a run's figures, the hints a run ends with, and what
umbra writes when it crashes or is asked where it is working. How to use
the `umbra` command, task by task, is in the [manual](README.md).

## Contents

- [Messages and logging](#messages-and-logging)
- [Reporting a render's figures](#reporting-a-renders-figures)
- [Hints at the end of a run](#hints-at-the-end-of-a-run)
- [When umbra crashes](#when-umbra-crashes)
- [Where umbra is working](#where-umbra-is-working)

## Messages and logging

umbra writes its messages to stderr, one line each, and nothing else to
stdout but results, such as the listing of `umbra devices`. Errors, warnings,
umbra's own lines and the progress of the render are shown; `-q`
(`--quiet`) shows errors only.

`umbra render` shows the coordinator's phases, each product's render and
denoise, which each end with their time and how much work they were, a line
for each file written, and for each frame a summary: its passes, the render
nodes and devices that rendered them, its render time, the slowest sync and
commit and the largest peak memory among the render nodes, and the
coordinator's own peak memory:

```text
Rendering renders/cornell_box/final/default/cornell_box.exr: 100% (256/256 spp), 1.70 s, done.
Denoising renders/cornell_box/final/default/cornell_box.exr: 100% (262,144/262,144 pixels), 104 ms, done.
Wrote renders/cornell_box/final/default/cornell_box.exr
Frame default: 256 passes on 1 render node, 2 devices in 1.70 s
  slowest sync: 15 ms, render node 1 (render-01)
  slowest commit: 4 ms, render node 1 (render-01)
  peak RSS: 668.7 MiB, render node 1 (render-01)
  coordinator's peak RSS: 212.4 MiB
```

A frame is named by its time code; the one frame of a stage without time
codes, rendered at USD's default time, is named `Frame default`.

A render node started with `umbra join` shows its own phases on its
machine, loading the stage and each frame's sync, commit and render:

```text
Loading stage: 100% (1/1 layers), 3 ms, 27 prims, done.
Syncing scene: 100% (13/13 prims), 15 ms, 30 triangles, 4.6 KiB, done.
Committing scene: 100% (2/2 devices), 4 ms, 62.7 KiB, done.
Rendering renders/cornell_box/final/default/cornell_box.exr: 100% (256/256 spp), 1.70 s, 262,144 pixels, done.
```

The render node `umbra render` starts shows none, since its coordinator
shows the render's progress on the same terminal.

A render ends with its cluster map (see [Clusters](README.md#clusters)), and one
that waited on something outside umbra, the disk, the network, or the
limits of a container, then with hints that say which setting of the system
would lift it (see [Hints at the end of a run](#hints-at-the-end-of-a-run)).

`UMBRA_LOG` adds the details of umbra's work, for diagnosing a problem. It
is a comma-separated list of entries, each a level for every component or
`<component>=<level>` for one, and optionally `:<destination>`:

```sh
UMBRA_LOG=debug umbra render scene.usda                # debug messages of everything
UMBRA_LOG=debug,gpu=trace umbra render scene.usda      # and trace messages of the GPU
UMBRA_LOG=usd=debug:/tmp/usd.log umbra render scene.usda   # appended to a file
UMBRA_LOG=debug:3 umbra render scene.usda 3>debug.log  # to file descriptor 3
```

- **Levels**: `debug`, and `trace`, which only debug builds have; the
  release image is a release build.
- **Components**: `core`, `device`, `gpu`, `usd`, `osl`, `oiio`, `ocio`,
  `oidn`, `vdb`, `osd`, `embree`, `cluster` and `ffmpeg`.
- **Destinations**: a file descriptor from 2 to 9, or the absolute path of a
  file the messages are appended to. A destination that cannot be opened
  stops umbra before any work starts.

At `debug`, the `usd` component breaks loading the stage and the sync
down: the bytes of the stage's layers on disk; the time loading spent
blocked on IO, and the major page faults and bytes umbra read and wrote
meanwhile (see `blocked_seconds` below); the prims that synced by
type, the meshes with how many were diced; each type's work, summed across
the threads that sync prims in parallel, so it can exceed the sync's own
time; the dicing's work beside its wall time and the CPU time umbra used
meanwhile, which shows how many cores refined the meshes, and its
triangles before and after; and the bytes the host copies hold, by kind.
At `trace`, each diced mesh has a line of its own.

```text
debug: usd: layers: 1 layer, 6.3 KiB on disk (0 with no file)
debug: usd: load: blocked on IO 0 ms; 0 major faults, 0 B read, 0 B written
debug: usd: sync: 7 meshes (7 diced), 3 materials, 1 light, 1 camera, 1 render settings
debug: usd: sync work: meshes 1.36 s, materials 1 ms, lights 1 ms, cameras 0 ms, render settings 0 ms
debug: usd: dicing: 7 meshes, 1.36 s of work in 264 ms, 1.38 s of CPU, 30 → 4,653,167 triangles
debug: usd: host copies: 186.6 MiB: points 35.6 MiB, indices 124.3 MiB, primvars 26.7 MiB, instances 1.0 KiB, materials 1.4 KiB, lights 512 B, cameras 136 B
```

The `device` component breaks the commit and each product down per device
at `debug`. The commit has one line per device: the bytes it holds after the
commit, the bytes it copied into its memory, its acceleration structures
kept, refitted and rebuilt, and its TLAS, each with its time. Each
product's render gives each device's sample passes, its share of them and
its time. These and the `usd` component's are a render node's lines, which
the render node `umbra render` starts writes beside the coordinator's:

```text
debug: device: commit cpu0: 38.4 KiB held, 4.5 KiB copied in 0 ms; 0 structures kept, 0 refit, 8 rebuilt in 0 ms; TLAS 8 instances in 0 ms
debug: device: commit cpu1: 38.4 KiB held, 4.5 KiB copied in 0 ms; 0 structures kept, 0 refit, 8 rebuilt in 0 ms; TLAS 8 instances in 0 ms
debug: device: render renders/cornell_box/final/default/cornell_box.exr cpu0: 144 passes (56%) in 2.75 s
debug: device: render renders/cornell_box/final/default/cornell_box.exr cpu1: 112 passes (44%) in 2.67 s
```

At `debug`, the `device` component also checks each change set before any
device commits it, against the change sets before it: an inconsistency
stops the render with an internal error that names it. Each commit then
logs what the devices hold, with a digest of it that does not depend on the
ids umbra gave the prims, so two renders of one stage can be compared:

```text
debug: device: change set check: change set 1: 7 prototypes (7 instances, 30 triangles, 0 emissive), 1 light, 3 materials, 1 camera, 0 textures added, 0 updated, 0 removed
debug: device: change set check: change set 1 is consistent; it holds 7 prototypes, 1 light, 3 materials, 1 camera, 0 textures (state d33c103d7089f303)
```

The coordinator's `cluster` component says at `debug` how each render node
joins, with its host, address and devices, and whether it was accepted or
why it was refused; each block of passes it assigns, with the rate that
sized it and the passes left to hand out; each render node's commit, what
fit and what sat out; and each leave, with the passes returned.

At `trace`, each device's line is followed by each batch of passes it
rendered: its first pass, its passes and its time, and each commit's line
by what it built, refitted or rebuilt of each prim.

When reporting a problem, run with `UMBRA_LOG=debug` and attach what it
prints.

## Reporting a render's figures

Every render writes the figures of each frame to a file of its own in the
run directory, `stats.<frame>.json` beside the frame's images, for a script
to read: one JSON object, on one line. The frame is numbered as the files
of a product named `$F4` are, its fraction kept: `stats.0001.json`,
`stats.0012.5.json`; a render of the default time writes `stats.json`.

```sh
umbra render scene.usda --settings=/Render/final --frames=1..24
jq '.render_seconds' renders/scene/final/1-24/stats.*.json   # each frame's render time
jq -s 'map(.render_seconds) | add' renders/scene/final/*/stats.*.json   # over every run
```

The coordinator writes the report: a frame's file comes once its products
are written and every render node that rendered it, the one `umbra render`
forks included, has sent its figures of it, while the next frame renders.
It is written whole to `stats.<frame>.json.tmp`, then renamed, so a script
never reads half a frame under its name, the files of the frames done
survive a render that is interrupted, and they can be read while the render
goes on. A render killed while it writes one leaves at most that `.tmp`
file. A file that cannot be written is said on stderr, and the render goes
on. A render of several frames has no file of totals: its frames' files add
up to it.

Each file stands alone: it says which run it measured. Each render node
sends the coordinator its own figures of each frame once the frame is
over, and the file carries them, raw, under `render_nodes`, its load of the
stage with the first frame it rendered. One file, wrapped here for
reading:

```json
{"schema": 3,
 "run": {"umbra": "0.1.0", "commit": "0fcdbdb02ceb", "scene": "shot.usda",
         "settings": "/Render/final"},
 "frame": 1001, "seconds": 31.2, "end_seconds": 40.6, "render_seconds": 30.1,
 "peak_rss_bytes": 1073741824,
 "products": [{"file": "renders/shot/final/1001-1100/beauty.1001.exr", "pixels": 2073600,
               "render": {"samples_per_pixel": 512, "films": 61},
               "denoise": {"seconds": 0.845, "device": "cpu"},
               "write": {"seconds": 0.096, "bytes": 33182510, "vars": 5, "channels": 15,
                         "compression": "zip", "blocked_seconds": 0.001,
                         "major_faults": 0, "read_bytes": 0,
                         "written_bytes": 33185792}}],
 "render_nodes": [
   {"number": 1, "host": "render-01", "passes": 384, "films": 31,
    "received_bytes": 1029701632, "rate": 12.8, "passes_returned": 0,
    "film_interval_seconds": 12.0, "film_seconds": 0.31,
    "load": {"seconds": 0.412, "layers": 3, "prims": 1204, "layer_bytes": 1288490,
             "fileless_layers": 1, "blocked_seconds": 0.002, "major_faults": 12,
             "read_bytes": 0, "written_bytes": 0},
    "seconds": 33.4, "peak_rss_bytes": 10522669875,
    "sync": {"seconds": 2.31, "prims": 1204, "triangles": 18400000, ...},
    "commit_seconds": 3.12,
    "devices": [{"name": "cpu0", "kind": "cpu", "fit": "fits",
                 "commit": {"name": "cpu0", "seconds": 3.1, "held_bytes": 1288490188, ...},
                 "passes": 384,
                 "products": [{"passes": 384, "batches": 295, "batch_seconds": 0.1,
                               "seconds": 29.9, "waiting_seconds": 0.4}],
                 "waiting_seconds": 0.7}],
    "film_wait_seconds": 0.02,
    "system": {"major_faults": 12, "memory_stalled_seconds": 0,
               "memory_limit_bytes": null, "memory_limit_reached": 0,
               "cpu_limit": null, "throttled_seconds": 0, "cpus": 32},
    "scene_file_system": null},
   {"number": 2, "host": "render-02", "passes": 128, "films": 9,
    "received_bytes": 303038464, "rate": 4.3, "passes_returned": 6,
    "film_interval_seconds": 12.0, "film_seconds": 0.29,
    "lost": true, "reason": "its connection closed"}]}
```

Sizes and counts are integers, and times are seconds as numbers. A field's
name gives its unit: `…_bytes` in bytes, `seconds` in seconds.

| Field | Meaning |
| --- | --- |
| `schema` | The version of these fields: 3. |
| `run.umbra` | umbra's version. |
| `run.commit` | The commit umbra was built from, ending in `-dirty` when its tree had changes; null when unknown. |
| `run.scene` | The scene, as given on the command line. |
| `run.settings` | The path of the RenderSettings prim rendered with. |
| `frame` | The frame's time code; null for the default time of a stage without one. |
| `seconds` | The frame's whole time on the coordinator, from its announcement to the end of its last write. |
| `end_seconds` | When the frame ended, the end of its last write, in seconds from the start of the run. The difference of two frames' is the wall time between their ends. |
| `render_seconds` | The frame's render, from its announcement to its last film folded. |
| `peak_rss_bytes` | The peak memory the coordinator held since it started, at the frame's end. |
| `products` | The frame's render products, in the render settings' order. |
| `products[].file` | The product's file. |
| `products[].pixels` | The pixels of the product's data window: those it renders, and those its denoise, when it has one, denoises, every one. |
| `products[].render.samples_per_pixel` | The samples rendered for each pixel. |
| `products[].render.films` | The partial films folded into the product's image. |
| `products[].denoise.seconds` | The time of denoising the product; `denoise` is absent for a product that does not denoise. |
| `products[].denoise.device` | Where the product was denoised: `cpu`, on the coordinator. |
| `products[].write.seconds` | The time of writing the product's file: each product writes one. |
| `products[].write.bytes` | The size of the file written, on disk. |
| `products[].write.vars` | The product's render vars, each a layer of the file. |
| `products[].write.channels` | The channels of every layer of the file. |
| `products[].write.compression` | How the file's pixels are compressed: `zip`. |
| `products[].write.blocked_seconds` | The time of the write during which umbra's cgroup was blocked on IO, from its pressure stall information; null when it cannot be read. See below. |
| `products[].write.major_faults` | The page faults of the write that read their page from the disk. |
| `products[].write.read_bytes` | The bytes the write read from the disk. |
| `products[].write.written_bytes` | The bytes the write wrote, counted as they reach the page cache, before the kernel writes them to the disk: about the file's size. |
| `render_nodes` | Each render node that took part in the frame, in the order they joined. |
| `render_nodes[].number`, `host` | The render node, by its number in the run and its host's name. |
| `render_nodes[].passes`, `films` | The passes the coordinator folded from its films of the frame, and those films. |
| `render_nodes[].received_bytes` | The bytes the coordinator received from it over the frame: its films, mostly. |
| `render_nodes[].rate` | Its passes per second, as its films measured it; null before one did. |
| `render_nodes[].passes_returned` | The passes it held that returned as it went, to be rendered again. |
| `render_nodes[].film_interval_seconds` | Its film interval over the frame, how often it sent the coordinator what it rendered, as the coordinator chose it: the mean over the blocks of samples it was handed; null when it was handed none. |
| `render_nodes[].film_seconds` | What each image it sent cost the coordinator over the frame, from letting it go to folding it whole, receiving it included: the mean over its images; null when none was folded. |
| `render_nodes[].lost`, `reason` | Present only for a render node lost during the frame, its connection closed or silent: `true`, and why. Such an entry holds only the fields above, the coordinator's measures, since the render node sent no figures of the frame. |
| `render_nodes[].left` | Why it left during the frame, cleanly; absent when it stayed. |
| `render_nodes[].load.seconds` | The time of its loading the stage; `load` comes with the first frame the render node rendered only. |
| `render_nodes[].load.layers` | The layers composed into the stage. |
| `render_nodes[].load.prims` | The prims a render traverses: active, loaded, defined and not abstract. |
| `render_nodes[].load.layer_bytes` | The on-disk sizes of the stage's layers backed by a file, summed. |
| `render_nodes[].load.fileless_layers` | The layers backed by no file (anonymous, in memory), which count 0 in `layer_bytes`. |
| `render_nodes[].load.blocked_seconds` | The time of the load during which its cgroup was blocked on IO, as `products[].write.blocked_seconds`. |
| `render_nodes[].load.major_faults` | The page faults of the load that read their page from the disk: OpenUSD memory-maps `.usdc` layers, so these are its reads of them. |
| `render_nodes[].load.read_bytes` | The bytes the load read from the disk; those the page cache served count 0. |
| `render_nodes[].load.written_bytes` | The bytes the load wrote to the disk. |
| `render_nodes[].seconds` | Its frame, from the start of its sync, which ran while the frame before rendered, to the frame's end. |
| `render_nodes[].peak_rss_bytes` | Its own peak memory since it started. |
| `render_nodes[].sync.seconds` | The time of syncing the stage's prims into umbra. |
| `render_nodes[].sync.prims` | The prims synced: every prim on the first frame, those that changed on a later one. |
| `render_nodes[].sync.triangles` | The triangles of the meshes synced, a subdivided mesh's after dicing. |
| `render_nodes[].sync.host_copy_bytes` | The bytes its copies of the synced prims hold, before they go to the devices: the sum of `sync.host_copies`. |
| `render_nodes[].sync.host_copies` | Those bytes by kind: `points_bytes`, the meshes' points; `indices_bytes`, their triangles and other indices; `primvars_bytes`, the values of their primvars and normals, and of their instances' primvars; `instances_bytes`, the transforms of the meshes' and lights' instances; `materials_bytes`, `lights_bytes` and `cameras_bytes`. |
| `render_nodes[].sync.prim_types` | The syncs of each type of prim, `meshes`, `materials`, `lights`, `cameras`, `instancers`, `settings` (the RenderSettings prims) and `unsupported` (the rprims of the types umbra does not take): the `prims` synced, and their `work_seconds`, their times summed across the threads that sync in parallel, which can exceed `sync.seconds`. |
| `render_nodes[].sync.dicing` | The subdivided meshes diced: their count, `meshes`; their `work_seconds`, summed as above; `seconds`, from the first dicing's start to the last one's end; `cpu_seconds`, the CPU time umbra used over those seconds, on every thread, which shows how many cores diced; and their `cage_triangles` before dicing and `triangles` after. |
| `render_nodes[].commit_seconds` | Its commit of the frame: the change set's build, then its slowest device's. |
| `render_nodes[].devices` | Each of its devices: its `name`, `kind` (`cpu` or `gpu`), its `fit` (`fits` when the frame's data fit it, `sat_out` when it sat the frame out), its `commit`, below, the `passes` it rendered, its render of each product, in their order (`passes`, the `batches` it took them in, `batch_seconds`, the mean time of one, null without any, `seconds` and, of those, `waiting_seconds`), and its `waiting_seconds` over the frame: the time it had no pass to render while the frame was current, waiting for a block of passes or for a product to end, and, once it left the frame's last product, until the frame ended. The sync, the commit and a frame it sat out are no waits. |
| `render_nodes[].devices[].commit` | The device's commit: its `name` and the `seconds` its commit took, then the parts of that time below. |
| `render_nodes[].devices[].commit.held_bytes` | The bytes the device's own allocations hold after the commit: its render data and its image, those Embree or CUDA allocate for it included. |
| `render_nodes[].devices[].commit.copied_bytes` | The bytes the commit copied or uploaded into the device's memory: almost none for a scene that did not change. |
| `render_nodes[].devices[].commit.copy_seconds` | The time of the rest of the commit: the copies or uploads, and the waits for them. |
| `render_nodes[].devices[].commit.structures_kept` | The acceleration structures of meshes and lights the device kept as they were. |
| `render_nodes[].devices[].commit.structures_refit` | Those it refitted to points that moved. |
| `render_nodes[].devices[].commit.structures_rebuilt` | Those it built anew, for the first time or again. |
| `render_nodes[].devices[].commit.structures_seconds` | The time of the refits and builds. |
| `render_nodes[].devices[].commit.tlas_instances` | The instances of the TLAS, which the device rebuilds at every commit. |
| `render_nodes[].devices[].commit.tlas_seconds` | The time of that rebuild. |
| `render_nodes[].film_wait_seconds` | The time its devices waited for passes while a film of theirs was still being sent, summed over its devices: what `network-buffer` reads. |
| `render_nodes[].system` | Its machine over the frame: `major_faults`, `memory_stalled_seconds`, `memory_limit_bytes`, `memory_limit_reached`, `cpu_limit`, `throttled_seconds` and `cpus`, as the hints read them; null where it cannot be read. |
| `render_nodes[].scene_file_system` | The network file system the scene's file is on, as the render node sees it (`nfs`, `smb`); null on a local one. |
| `hints` | The hints the frame fired (see [Hints at the end of a run](#hints-at-the-end-of-a-run)), each with its `rule`, the `render_node` it is about when it is about one, by its host's name, the `figures` it read, by name, its `finding` and its `remedy`, as the log writes them. Absent when the frame fired none. |

The time blocked on IO tells a load or a write that waited on the disk from
one that parsed or compressed: a large share of `seconds` in
`blocked_seconds`, with `read_bytes` or `major_faults` high, means a slow,
cold or throttled disk; near zero, from a warm page cache, means the time
went to umbra's own work. It is the wall time during which at least one
task of umbra's cgroup (v2) was stalled on IO, read from the `io.pressure`
file of that cgroup. In a container, the cgroup is the container's, and the
time is umbra's. Outside one, the cgroup is the user's session, so the IO
of every other process of the session in the same span counts too. Without
cgroup v2, or with the kernel's pressure stall information disabled, it is
`null`, and the other three figures are still given; they are umbra's own
wherever it runs.

Adding a field keeps `schema` at its version; renaming or removing one, or
changing what it holds, bumps it. A script that ignores the fields it does
not know reads every file of the same `schema`.

## Hints at the end of a run

A render that waited on something outside umbra ends with hints: each says
what held the render back, the figures that show it, and which setting of
the system would lift it. The coordinator reads them all: those of a
machine once for itself and once for each render node, from the figures it
sent, each then naming it, those of the network and `film-interval` once
for each render node's connection, and `too-few-passes` once per frame.
They come after the cluster map, at info, each once however many frames
fired it, and each line starts with `hint:`, its remedy indented under it:

```text
hint: the container's CPU limit, 4 CPUs, held umbra back 12.00 s of the frame's 40.00 s (30%); its threads may run on 32 CPUs.
      Give the container the CPUs umbra runs on:
      podman run --cpus=32 ...
```

A hint fires only when a figure of the render and a figure of the system
agree on the cause; a phase shorter than a second fires none. On a healthy
machine a render ends with no hint. The rules, by the name the report gives
them:

| Rule | Fires when | Remedy |
| --- | --- | --- |
| `memory-limit` | The frame took 1,000 major page faults or more while umbra's cgroup reached its memory limit. | A memory limit for the container of 1.5 times the larger of the peak RSS and the limit, in GiB: `podman run --memory=24g`. |
| `cpu-limit` | The cgroup's CPU limit, below the CPUs umbra may run on, throttled umbra 10% of the frame or more. | A CPU limit of the CPUs umbra may run on: `podman run --cpus=32`. |
| `load-io` | Loading the stage was blocked on IO half its time or more. | On a network mount, the commands that measure its throughput (`dd`) and the link's speed (`ethtool`); on a disk, `iostat -x 1`, whose `r_await` is the disk's latency. |
| `write-io` | Writing a product was blocked on IO half its time or more. | As `load-io`, for the file written; on a disk, `w_await`. |
| `network-buffer` | A render node's devices waited for passes, while a film of theirs was still being sent, 10% of their render time or more, while the render node's kernel or the coordinator's caps the connection's buffer below the size umbra wants for it. | The kernel's limits raised to that size, on the coordinator's machine and the render node's: `sysctl -w net.core.rmem_max=6250000 net.core.wmem_max=6250000`. |
| `retransmissions` | 1% or more of the TCP segments sent to a render node in the frame, and 100 or more, were sent again. | The commands that find the link's errors: `ethtool -S`, `ip link show` and `tracepath` to the render node. |
| `film-interval` | Keeping a render node's images within a tenth of the coordinator's time needed a film interval beyond a minute, at which it was held: its images took more of the coordinator's time. Its figures are the image's mean `film_seconds`, of which `fold_seconds` folding it, the rest receiving it, the `film_interval_wanted_seconds` and the `render_nodes` it was chosen among; it says whether receiving or folding took most of an image's time. | For a render of several frames, a render farm: the frames split across machines, or smaller clusters, each rendering its own with `--frames=A..B`. For a render of one frame, fewer render nodes joined to `--cluster`: as many as keep the images within a tenth of the coordinator's time. |
| `too-few-passes` | The frame had fewer passes, its products' samples per pixel summed, than devices it fit, and its render took a second or more: some devices had nothing to render. Its figures are the `passes`, the `devices` and the `idle_devices`. | Fewer render nodes joined to `--cluster`: as many as suffice, those of the most devices first, from the devices they announced; or the frames spread over machines with `--frames=A..B` on each. |

A remedy gives a value only when it follows from what umbra measured; when
it depends on what umbra cannot measure, such as a disk's throughput, it
gives the commands that measure it. umbra never changes the system, and
never runs the commands it suggests. Each frame's stats file also carries
the hints that frame fired, under `hints`.

## When umbra crashes

When umbra dies on a fatal signal (SIGSEGV, SIGILL, SIGBUS, SIGFPE or
SIGABRT), it first writes a report on stderr, and only there:

```text
umbra crashed: SIGILL: illegal opcode
  fault address 0xffff8a024444, pc 0xffff8a024444
umbra version 0.1.0 (Release, armv8.2-a+fp16+dotprod+rcpc)
stack, innermost first:
  #0 0xffff8a024444 (/opt/umbra/lib/libOpenImageDenoise_device_cpu.so.2.5.1+0x24444)
  ... (callers unknown: the unwinder found no call frame information for this frame)
objects:
  /opt/umbra/lib/libOpenImageDenoise_device_cpu.so.2.5.1
```

The first lines name the signal and its reason, and where it struck; then
come umbra's version and build, and the stack, innermost first, each frame
with the file it lies in, its offset there and the function, with the
frame's offset in it: `umbra::film::SamplePixelFilter()+0x3e`. Function
names leave out their parameters and template arguments (`<>`). A frame of
a library that keeps no symbols has no function, or only the one the
library exports around it. Code built without call frame information, as
some of the denoiser's is, ends the stack at its frame, as above. With the
build ID and the offsets, umbra's developers find the file and line of
each frame. Copy the whole report into a bug report. Then umbra dies of the
signal as it would without the report: the shell says so
(`Illegal instruction (core dumped)`), the exit status is 128 + the signal,
and a render's run is left failed and resumable by running it again.

## Where umbra is working

To see where a running umbra is working, a render that seems stuck or
slower than it should be, say, send it SIGUSR1. It writes the stacks of all
its threads on stderr, and only there, then carries on as if nothing had
happened:

```sh
kill -USR1 <pid>
pkill -USR1 -x umbra    # every umbra of the machine, a container's included
```

```text
umbra 0.1.0 (Release, armv8.2-a+fp16+dotprod+rcpc): stacks of 14 threads on SIGUSR1, pid 4242, 12:03:41 UTC
thread 4242 (umbra):
  #0 0xffff8a1b2c3c (/usr/lib/aarch64-linux-gnu/libc.so.6+0x95aac)
  #1 0xffff8a1b5f1f (/usr/lib/aarch64-linux-gnu/libc.so.6+0x98f1f) pthread_cond_wait+0x1ff
  #2 0xffff8a3c1a7b (/opt/umbra/lib/libc++.so.1+0xa1a7b) std::__1::condition_variable::wait()+0x1b
  #3 0xaaaab1c2d3e3 (/opt/umbra/bin/umbra+0x1d3e3) umbra::delegate::internal::(anonymous namespace)::FrameSchedule::AwaitLeft()+0x64
  ...
thread 4250 (tbb-worker-3):
  #0 0xffff7e123456 (/opt/umbra/lib/libOpenImageDenoise_device_cpu.so.2.5.1+0x24448)
  ...
thread 4261 (accept): no answer
objects:
  /usr/lib/aarch64-linux-gnu/libc.so.6 build ID a2f2...
  /opt/umbra/bin/umbra build ID 3f9a...
```

The first line gives umbra's version and build, the number of threads, the
process and the time, in UTC. Then comes each thread, with its ID, its name,
after what it does (`accept`, `progress`, `tbb-worker-3`, as `top -H` shows
them too), and its stack, innermost first, each frame with its function, as
in a crash report. A thread that does not answer within three seconds is
listed with `no answer`. A snapshot is one moment: send SIGUSR1 again a
little later to see whether the threads have moved.

In the terminal, Ctrl-\ (SIGQUIT) writes the same report, then ends umbra:
it dies of SIGQUIT, with a core dump, and the shell's exit status is 131.
Ctrl-\ is the way to end an umbra that no longer answers Ctrl-C, and its
report tells where it hung; copy it into a bug report.

