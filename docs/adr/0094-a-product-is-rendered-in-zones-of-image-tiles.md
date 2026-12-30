# A product is rendered in zones of image tiles, each image tile through all its passes

This decision states how the work of a render product is split between the
devices of a run, as it is built. It takes the place of three decisions, which
it supersedes:

- docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md, which split
  the samples of a product and not its pixels. Each device took a few passes of
  the whole image at a time. What stands of it is restated here: what a sample
  pass is, the film and its merge, the one counter, the ledger of the
  coordinator node, the display and the progress.
- docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md,
  whose limits sized a batch of passes. Its share by rate sizes a zone here.
  Its limit on the tail, under which a slower device stepped aside, is gone:
  "Considered options" says why.
- docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md, which first
  split the pixels again, and decided four other things under that title. This
  decision keeps its split of the work and its image tile order. The others have
  a record each: docs/adr/0095-path-guiding-learns-before-the-image-renders.md,
  docs/adr/0096-a-run-uses-one-kind-of-device.md and
  docs/adr/0097-adaptive-sampling-is-decided-by-the-holder-of-a-zone.md.

It also takes over the part of
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md that
splits the work: its section "A batch lasts about 100 ms on every device", and
the image tiles of a batch in its section on the CPU device. The rest of ADR
0071 stands.

Everything that this decision decides is built. CPU devices and GPUs take their
work in the same way, as zones, and differ in how large a zone they take.

Two words are kept apart here. An **image tile** is a square of pixels that a
CPU thread renders. A **texture tile** is a block of texels that a texture cache
reads from a file.

## Why

The textures of a film scene do not fit in memory. A device keeps the texture
tiles it used last in a cache, and reads the others from files. Those reads are
what umbra wants fewest of.

Under ADR 0021, a device rendered a few passes of the whole image, then a few
more. Every time it went over the image, it needed the texture tiles of the
whole image again. A cache smaller than those had dropped them since.

A thread that renders every pass of an image tile before it moves on needs the
texture tiles of that image tile once. The next image tile lies beside it, and
shares many of them.

A prototype counted the reads (#1406). It rendered two scenes at 3840 × 1608 and
64 passes, on 64 threads, and replayed their texture requests through simulated
caches:

- **a landscape**, the Moana Island Scene. Most rays that bounce leave for the
  sky. The frame touches 181 MB of texture tiles;
- **an interior**, Netflix Animation Studios ALab, with its 4K textures. Rays
  bounce from wall to wall. The frame touches 2.4 GB.

These are the texture tiles read, in thousands, by the size of the cache. A
**sweep** goes once over the image, and gives each image tile several passes
before the next one. The two sweeps here are one of 16 passes and one of 48, of
image tiles of 16 × 16 pixels:

| Landscape | 8 MB | 64 MB | 128 MB | 256 MB |
| --- | ---: | ---: | ---: | ---: |
| ADR 0021, batches of 1 pass | 13,759 | 7,607 | 1,481 | 304 |
| ADR 0021, batches of 4 passes | 7,117 | 3,592 | 1,798 | 304 |
| Two sweeps, row by row | 1,517 | 594 | 541 | 304 |
| **Two sweeps, Hilbert order** | 1,479 | **668** | 528 | 304 |
| Two sweeps, spiral | 1,909 | 710 | 533 | 304 |

| Interior | 8 MB | 64 MB | 256 MB | 1 GB |
| --- | ---: | ---: | ---: | ---: |
| ADR 0021, batches of 1 pass | 1,707,852 | 520,335 | 89,378 | 6,972 |
| ADR 0021, batches of 4 passes | 1,685,634 | 421,873 | 62,999 | 1,990 |
| Two sweeps, row by row | 1,414,727 | 229,122 | 7,997 | 260 |
| **Two sweeps, Hilbert order** | 1,274,403 | 172,791 | **2,652** | 273 |
| Two sweeps, spiral | 1,474,617 | 250,540 | 10,184 | 262 |

- **Two sweeps read less in both scenes**, wherever the cache does not hold the
  whole frame. Against batches of one pass, Hilbert order reads 11 times less in
  the landscape with 64 MB. In the interior it reads 3 times less with 64 MB,
  and 34 times less with 256 MB.
- **One sweep reads less still in the landscape**, 1.8 times less than two with
  64 MB, and as much in the interior. That is what this decision takes.
- **An interior needs a larger cache.** With 64 MB, 98% of its reads come from
  hits after a bounce, which land anywhere in the room. The order of the image
  tiles gathers the rays of the camera, and helps those little.
- **The gain grows with the passes.** The landscape at 256 passes and 64 MB
  reads 29,983 thousand in batches of one pass, and 632 thousand in two sweeps
  row by row: 47 times less.
- **A cache that holds the whole frame makes the order irrelevant.**

The prototype gives every surface a gray that sends back half of the light,
since umbra does not read textures yet. It leaves out the fur and the cloth of
the interior, which are curves.

## The decision

### A sample pass is one sample of every pixel

A render product is one image file of a frame. Each of its pixels is the mean of
many samples. A **sample pass** is one sample of every pixel of the product's
data window. The passes of a product are numbered from zero to its samples per
pixel, and pass `s` draws sample `s` of each pixel's sequence. So which device
renders a pass does not change what the pass computes.

Each sample counts for its own pixel alone, with weight 1. The pixel filter is
sampled, and not splatted: a sample's place within its pixel follows the
filter's distribution, and no sample writes to a neighboring pixel. So the pixel
filter is non-negative.

A film holds, for each pixel, the running mean of its samples in float32, and
their count (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md). A
step of `m` samples whose mean is `x` updates a pixel's mean `μ` of `n` samples
to `μ + (x − μ)·m / (n + m)`. A running mean keeps the film's size, and stays
accurate at any number of samples, where a float32 sum loses precision as it
grows.

Each device renders into a film of its own, in its own memory, which covers the
whole data window. A device hands its film over to the host, and the host joins
the films of its devices pixel by pixel, each weighted by its count. The
coordinator node folds what the render nodes send in the same way. So a pixel's
value is the mean of all its samples, whichever devices rendered them.

### The image tiles are numbered along a path

A product's data window is cut into image tiles of 16 × 16 pixels. The last
column and the last row are cut at the window's edge. The image tiles are
numbered along a path through the image, the **image tile order**.

The numbers follow one of three paths. Code names them by an enum,
`ImageTileOrder`, and a stage chooses one by the render setting
`umbra:imageTileOrder`:

| Value | Enumerator | The path | For |
| --- | --- | --- | --- |
| `hilbert`, the default | `kHilbert` | a Hilbert curve, which stays close to where it was | the fewest reads in most scenes |
| `scanline` | `kScanline` | row after row, from the top | a landscape, whose textures lie in bands |
| `spiral` | `kSpiral` | from the center outwards | seeing the middle of the image first |

```text
 hilbert             scanline            spiral
  1  2 15 16          1  2  3  4          7  8  9 10
  4  3 14 13          5  6  7  8          6  1  2 11
  5  8  9 12          9 10 11 12          5  4  3 12
  6  7 10 11         13 14 15 16         16 15 14 13
```

- One function numbers the image tiles for each value. Nothing else depends on
  the order, so another one is a value and a function.
- The coordinator node reads the setting, and numbers the image tiles for every
  render node.
- **The order does not change the image**, up to rounding. It changes the reads,
  and which part of the image clears first.

### An image tile goes from pass 0 to its last

A thread of a CPU device takes an image tile, and renders its passes from 0 to
its last. Then it takes the next one. So a product goes over its image once:

```text
 thread 1   image tile 1: passes 0 ──▶ N     image tile 4: 0 ──▶ N     ...
 thread 2   image tile 2: 0 ──▶ N            image tile 3: 0 ──▶ N     ...
```

Nothing waits for the whole image before the end of the product. The number of
passes is free.

### A step of 16 passes

A thread renders an image tile in **steps** of 16 passes. The sampler's samples
are spread evenly in each group of 16. A step ends at a multiple of 16, or at
the last pass. Between two steps, a thread may do two things, and it then goes
on with the same image tile:

- it pauses while the device hands its film over, for a partial film, the
  display or the checkpoint;
- it gives its image tile back, when the run suspends or stops.

So a film may hold image tiles that are not finished. A thread that waits for
the others waits for one step at most.

### The devices take zones from one counter

A **zone** is a run of image tiles with consecutive numbers, with every pass
left of each. Along the path, consecutive image tiles are neighbors, so a zone
is a patch of the image. So the textures of a device's cache are those of its
part of the image.

- The devices of one process share one counter, which holds the number of the
  next image tile that no device has taken. A device takes a zone from it,
  renders it, and comes back for the next. A faster device comes back sooner,
  and takes more.
- The counter is all that the devices share while a product renders, besides the
  stop flag, the progress and the request for their films. A device touches it
  once per zone, never per sample. Within a zone, it reads only its own memory
  (docs/adr/0013-devices-render-from-their-own-memory.md).
- A zone has one holder at a time. So the passes that a pixel holds are always
  the first ones, `[0, n)`, and its count of samples says which. A film needs no
  list of the passes it holds: it says how many passes it holds in each zone.
- **At the end of a product, idle threads split the image tiles that are left**
  into parts of 8 × 8 pixels, a part for each thread. The split is by pixels,
  and never by passes, so the passes of a pixel are always rendered in order.

### The coordinator node hands zones to the render nodes

The devices that share a product frame are on several render nodes
(docs/adr/0035-only-the-render-node-renders.md). No counter in memory reaches
them all. So the coordinator node owns the counter of each product frame, in a
**ledger** of where each pass of each image tile is. A pass is in one of four
places:

- not yet handed out;
- held by a render node;
- returned by a render node that is lost or gone, or by a GPU that failed;
- folded into the product film.

```text
 coordinator node                         render node

 ┌─────────────────┐   a zone       ┌──────────────────┐  zones
 │ ledger          │  image tiles   │ feed             │ ───────▶ cpu0
 │ next: 640       │  64–639        │ left: 320–639    │ ───────▶ cpu1
 └─────────────────┘ ─────────────▶ └──────────────────┘
```

- **A render node asks for a zone, and the ledger cuts it one**: the next image
  tiles, returned ones first, with every pass left of them. No two render nodes
  hold the same image tile.
- **A zone is small: the work of its render node's film interval T, and never
  more** (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md). T is
  from 1 s to 60 s. The coordinator node measures each render node's rate r
  from the films it sends, in passes of the whole image per second. With I the
  image tiles of the image, a zone holds at most `r · T · I` passes of image
  tiles. So there is always small work to take, and no render node holds hours
  of work while another holds minutes.
- **Near the end of a product, a zone is the render node's share by rate of
  what is left**, as the next section states it. The render nodes that share
  are those that have committed the frame with a device that fits. A zone is
  the lesser of the work of T and of that share.
- **Two zones have no limit in time**, since nothing measures them. One is the
  first zone of a render node with no rate yet: 64 image tiles on CPU devices,
  and 256 on GPUs. The other is a zone of one image tile, which nothing splits.
- **The render node keeps its zones in a feed**, which stands in for the
  counter. Its devices take smaller zones from it, as they would from a counter
  of their own. The render node asks for the next zone before its devices run
  out, with one request on its way at a time.
- **A pass leaves the ledger once a film that holds it has folded.** So a pass
  is rendered once, whichever render node renders it.
- **A display shows the product film after each fold**: the whole data window,
  with the image tiles that have arrived. Nothing that a device runs waits for a
  display.
- **The progress of a product counts what has folded**, and what the heartbeats
  of the render nodes say is finished and in no film yet.

### One rule sizes a zone: the share by rate

Whoever takes work takes it by its capacity. The faster takes more, and the
slower takes less. That one rule holds at both levels: between the render nodes
of a run, and between the devices of a render node. It is written once
(`include/umbra/contract/pass/share_by_rate.h`). A **taker** is a render node
or a device.

The work of a zone is its passes of image tiles: an image tile through 64
passes is 64 of them. A taker's rate is the work that it renders per second.

- **A taker's part of the work left follows its rate.** Two takers of one speed
  have half each. With parts by rate, the takers end together, as far as the
  rates are right.
- **A taker takes half of its part**, and comes back for more. A rate is a
  guess: it is measured on the image tiles before, and sky is fast where
  foliage is slow. Half of the part leaves a taker that guessed its time too
  low the time to catch up, as factoring does. So the zones shrink towards the
  end of the work, down to single image tiles.
- **Until every taker has a rate, a taker takes an equal part, halved**: one
  part in 2N of the work left, for N takers.
- **A share is at least one pass of an image tile, and a zone cut from it holds
  at least one image tile.** Two takers never split an image tile. The last
  image tile of the work goes to the taker that asks for it, the slowest
  included.
- **A taker alone takes all the work at hand.**

With L the work left, r the taker's rate, R the rates of the other takers added
up, and N the takers:

```text
share = ⌈L · r / (2 · (r + R))⌉      once every taker has a rate
share = ⌈L / (2 · N)⌉                until then
```

### A CPU device sizes its own zones

A render node may have several CPU devices, the NUMA nodes of its machine. Each
takes a zone of its own size from the work at hand, the zones that its render
node holds. That size is the device's share by rate, and nothing else limits
it.

- **Each device shows the others one thing**, through lock-free atomics: its
  time per pass of an image tile. Its rate is one over that time.
- **A device's time lasts the run.** It keeps a smoothed average of its time per
  sample, one pass of one pixel, from one product to the next, and from one
  frame to the next. The average moves half of the way to each new time.
- **A device that has measured nothing takes one image tile for each of its
  threads.** So does the first device to reach a product, while others are still
  to come.
- **No device steps aside.** A device that asks for work gets a zone while work
  is at hand.
- **A device that asks while no work is at hand takes one image tile of the
  zone that arrives next.** Its share of nothing is the least share. It takes
  its share of the rest of that zone as it starts the image tile.

The share holds between the CPU devices of one render node, in a run on CPU
devices (docs/adr/0096-a-run-uses-one-kind-of-device.md). A GPU takes zones of a
fixed size, as the next section says.

### A GPU

A GPU holds each texture whole in its memory, so the order costs it no reads. It
takes zones of at most 256 image tiles, whatever the other GPUs of its render
node do, and renders all the pixels of its zone at once, in steps of 16 passes.
One step of such a zone is 16 passes of 65,536 pixels. That is 2²⁰ paths, as
many as a GPU carries at once: its **wave**
(docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md). Between
two steps, its host thread does what a CPU thread does.

A scene whose textures do not fit in the GPU's memory renders on CPU devices.
The 4K textures of the interior above take 640 GB. #1202 is to load a GPU's
texture tiles on demand.

### A lost zone, and a checkpoint

- When a render node is lost or leaves, every pass that it held and no film of
  it brought returns to the ledger. Returned passes go out before new ones.
- When a GPU fails and its render node goes on, the render node says which
  passes the GPU lost (`kPassesLost`), and those return.
- The product film says how many passes each pixel holds, and the new holder of
  a zone goes on from there.
- A checkpoint holds the counts of samples per pixel. A resumed run starts each
  ledger with the checkpoint's passes folded, and hands out the image tiles that
  are not finished.
- A run may stop every pixel at a given pass, and another may go on from it
  (#1416). Each such stop goes over the image once more.

## Considered options

- **Sample passes of the whole image, in batches** (ADR 0021). The image appears
  whole from the first batch, and clears as the passes go. But each batch needs
  the texture tiles of the whole image again. With 64 MB, batches of 4 passes
  read 2.1 times less than batches of one in the landscape, and 1.2 times less
  in the interior, far from what a sweep gains.
- **Two sweeps: a short one of 16 passes over the whole image, then a long one
  for the rest.** ADR 0088 first chose it. The whole image is seen early, at
  full size, on every kind of run. But the long sweep waits until the short one
  has folded, and its zones carry the estimates of the first passes. In the
  landscape, the short sweep costs 1.8 times the reads of a single sweep with 64
  MB. In the interior it costs nothing there. Path guiding was to learn from it,
  and learns from a phase of its own
  (docs/adr/0095-path-guiding-learns-before-the-image-renders.md).
- **More sweeps**, with stops at 16, 64 and 256 passes or at 16, 32, 64 and 128.
  In the landscape, they read 2.5 and 4 times as much as one sweep, with image
  tiles of 32 × 32 in Hilbert order at 64 MB. Once each zone decides for itself,
  adaptive sampling needs none of them.
- **Rows as the default.** In the landscape, rows read 11% less than Hilbert
  order with 64 MB. In the interior they read 33% more with 64 MB, and 3 times
  more with 256 MB. With texture tiles of 64 KiB and a cache of 64 MB, Hilbert
  order reads less in both scenes.
- **Morton order**, a path of nested squares with jumps between them. It reads
  up to 10% more than Hilbert order in the interior, and at most 2% less in the
  landscape.
- **Rows in alternate directions.** They read as many texture tiles as rows in
  the landscape, or a little fewer, and 7 to 25% fewer in the interior from 64
  MB to 256 MB. Hilbert order gains more there.
- **An order by texture.** A short sweep tells which texture tiles each image
  tile asks for, and a long one follows image tiles that share them. It reads 8%
  more than Hilbert order in the interior with 64 MB, and 40% more with 256 MB.
- **Several devices of one kind for each image tile.** Every decision to stop
  would wait for all of them, and each CPU device would read the same textures.
- **Larger waves, with their hits sorted.** A wave is the paths that a device
  carries at once. Waves of 262 thousand paths, in image tiles of 128 × 128,
  read 3.3 times less than Hilbert order with 16 × 16 in the interior with 64
  MB, and 2.8 times more with 256 MB. In the landscape they read 1.5 times more
  with 64 MB. They pay only where the cache is a small part of what the frame
  touches. The wave of ADR 0071 stays, and #1204 takes up the sort once devices
  read textures.
- **Larger image tiles.** With 32 × 32 pixels, the two sweeps in Hilbert order
  read 2.4 times more in the landscape with 8 MB, and 2.7 times more in the
  interior with 256 MB. Small image tiles also end a product sooner.
- **float32 or float64 sums in the film.** A float32 sum loses precision at
  thousands of samples. A float64 sum doubles every film.
- **Devices adding their samples straight into the render buffers.** Devices
  would write host memory at every step, across sockets and the PCIe bus, under
  a lock or atomics, while the others render.
- **Equal static shares of the image, one per device.** The fastest device would
  wait for the slowest.
- **A small product renders on its fastest device alone.** This needs a
  threshold of what is small, and which device is fastest, before any measure.
- **The share of one part in 2N once the takers have rates.** It ignores their
  speeds, and splits a fast taker's zones while a slow one renders.
- **A limit on the tail, between the devices of a render node** (ADR 0078, and
  this decision as first built, until #1511). A device took only the work that
  it finishes before the other devices finish the rest, and **stepped aside**
  when that was none: it waited on its feed, or left the product. The rule
  needed each device to show when its zone ends, a count of the whole passes
  that the others finish by a given time, and a last taker that never steps
  aside. Its case was a CPU device beside a GPU. A run has one kind of device
  (docs/adr/0096-a-run-uses-one-kind-of-device.md), so it served the NUMA nodes
  of one machine, which differ little in speed. What it gains has a ceiling.
  With the share by rate and right rates, the devices end together, but for the
  last image tile, which no two devices split. So the limit saved at most the
  time by which the slowest device renders one image tile later than the
  fastest, once for each product. A render of hours does not show it, so it went
  with no measure, and with it the two forms of the share: `L · r / (r + R)`
  between devices, and half of it between render nodes.
- **A zone as large as the share alone, with no limit in time.** Early in a
  large product, a share is hours of work, and a render node that is lost or
  slows down holds it all. The film interval bounds the zone first.

## Consequences

- **A display fills along the image tile order**, with image tiles that are
  nearly final, and does not clear everywhere at once. A mistake in a corner may
  show late. The small image of a learning phase shows the frame before that
  (docs/adr/0095-path-guiding-learns-before-the-image-renders.md). The order
  `spiral` starts at the middle.
- **Image tiles do not cost the same**, as passes did. Sky is fast, and foliage
  is slow. The time of an image tile is a rougher guess than the time of a pass,
  so zones get smaller towards the end of a product.
- The ledger, the counter, the feed of a render node, the batch and the protocol
  count image tiles. A film and the protocol carry no ranges of passes.
- A slower taker takes less of a product, and never none. As far as the rates
  are right, the tail of a product is at most the time by which the slowest
  taker ends one image tile after the fastest.
- The aside wait, the time that devices waited after they stepped aside, leaves
  the stats report and the wire with the stepping aside.
- A device takes half of its part of the work at hand, and so comes back to the
  counter or the feed more often than with its whole part. It still touches
  them once per zone, never per sample.
- A device's first product of a frame starts from the time it measured on the
  frame before. A change of scene between frames costs one zone sized from the
  old time.
- The smoothed average weighs every step alike, a short one as much as a long
  one.
- Each device's film is as large as the data window. Host memory holds the
  window once per CPU device, and each GPU holds it once.
- An image is the same up to rounding from run to run on one kind of device. The
  steps and the zones change with the times that the devices measure, and a
  running mean rounds by how its passes were cut. No mode makes an image the
  same bit for bit.
- The figures above are of two scenes, and count reads, not time. The size of
  the image tile and the default order are tuned again once devices read
  textures.
