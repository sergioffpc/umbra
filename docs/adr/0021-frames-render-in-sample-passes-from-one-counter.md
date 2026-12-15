# A frame is rendered in sample passes that devices take from one counter

This decision supersedes
docs/adr/0014-frames-render-in-tiles-from-one-counter.md and
docs/adr/0015-tiles-reach-the-render-buffers-as-they-finish.md. It settles
again how the work of a render product is split between the devices of a
render, which docs/adr/0004-render-devices.md left open, and what devices
share after the commit, which
docs/adr/0013-devices-render-from-their-own-memory.md restricts to the
commit and the merge of their films: besides those, they share one counter
while a render product renders. It is revised by
docs/adr/0027-devices-run-one-frame-ahead.md, under which a device that
runs out of passes of a frame starts the next one, and each render product
has a counter of its own. ADR 0027 is superseded by
docs/adr/0036-frames-render-one-after-another.md, under which frame N+1
starts only once frame N is folded. It is revised by
docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md, under which a product
resumed from a checkpoint has a counter that hands out only the passes the
checkpoint does not hold, rather than starting at zero, and a device hands
the host its film with the ranges of the passes it holds, besides its count.
It is revised by the distributed render of
docs/adr/0035-only-the-render-node-renders.md, as **One counter on the
coordinator** below says: in a distributed render the counter of each
product frame is the coordinator's, which hands its passes out in blocks
to render nodes, keeps them in a ledger until a film of them has folded,
and seeds it from the checkpoint a run resumes from.
It is revised by
docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md, under
which a var's variance is held as the mean of its squares and a
Cryptomatte var as the K IDs of highest coverage, each still a mean
weighted by passes.
It is revised by
docs/adr/0044-adaptive-sampling-decides-at-pass-boundaries.md, under
which a pass covers only the pixels still active, from a mask the
coordinator computes at fixed passes, and films count samples per pixel.
It is revised by
docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md, under
which every film holds a count of samples per pixel, its first plane, the
weight of every merge and fold of it instead of one count of passes per
film, each var declares how its plane folds, and a partial film's chunks
end on a pixel.
It is revised by
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md,
under which a batch lasts about 100 ms, its size following the time its
device measures per pass rather than a constant per kind of device, a CPU
device renders a batch tile by tile, and an image rendered by one device is
the same up to rounding from run to run, no longer bit for bit.

umbra's render pass renders a frame one render product at a time, each with
its camera, its image, its render vars and its samples per pixel. Until
this decision a product's data window was split into tiles of 64×64 pixels
that devices took from one counter. Splitting the pixels makes every
device's work a part of the image, final when it is rendered, but it fixes
the order in which the image appears and leaves no room to decide, as the
render goes, how many samples a pixel still needs. This decision splits the
samples instead.

## One counter of sample passes per render product

A sample pass is one sample of every pixel of a product's data window. The
passes of a product are numbered from zero to its samples per pixel, and
the number of a pass is the index of the sample it draws in every pixel:
pixel `p` in pass `s` draws sample `s` of `p`'s sequence
(include/umbra/sampling/sampler.h). Which device renders a pass therefore
does not change what the pass computes.

Every device of the render takes passes from one atomic counter, the next
pass to render, which the render pass resets to zero for each product and
keeps in host memory, on a cache line of its own. Each device is driven by
a thread of the host, which takes a batch of consecutive passes with one
`fetch_add` of the batch's size, has the device render them, and takes the
next batch, until the counter reaches the product's samples per pixel. The
last batch is cut at that number, so a product renders exactly the samples
it asks for. A GPU's kernels never read the counter: its host thread does.

Each kind of device has its own batch size, a constant chosen to fill its
hardware: a few passes for a CPU device, which spreads each batch over the
pixels across the threads of its arena; enough passes for one launch of a
GPU to run for a few tens of milliseconds. The constants are tuned by
measuring. A device that renders faster takes more batches, so the faster
devices render more of the samples, without umbra measuring their speeds
during the render.

A batch is rendered pixel by pixel: a pixel draws all the samples of the
batch, accumulates them in registers, and updates its value in the film
once. A batch thus reads and writes the film once per pixel, not once per
sample.

The counter is the only data the devices share while a product renders,
and each device touches it once per batch, outside the hot path: no sample,
path or pixel reads it.

## Films hold running means

Each device renders into a film of its own, in its own memory: on its node
for a CPU device, in its memory for a GPU. A film covers the whole data
window, in float32, for every render var of the product, and holds for each
the running mean of the samples the device has rendered, with the number of
passes it has rendered. A batch of `m` samples whose mean is `x` updates a
pixel's mean `μ` of `n` samples to `μ + (x − μ)·m / (n + m)`. A running
mean keeps the film's size and stays accurate at any number of samples,
where a float32 sum loses precision as it grows. The device keeps its film
across the products and frames of a render, and reallocates it only between
products, when a data window or its vars need more than it holds.

Every render var is the mean of its samples, as it was in tiles: color,
albedo, normal and depth alike. A pixel's value converges to the same value
whatever device rendered its samples.

## The merge

When the counter is exhausted and a device has rendered its last batch, it
hands its film and its count of passes to the host from its own thread: a
GPU through a device-to-host copy. Once every device has returned, the
render pass's thread merges the films into the render buffers, var by var:
each pixel's value is the mean of the devices' means weighted by their
counts. It merges the devices in a fixed order, the order of the render's
devices, so the same devices with the same counts give the same values. A
device that took no pass is left out. The product is rendered when the
merge is done; the denoiser then runs on the merged buffers, as before.

## The display

A display, when the render has one, shows the product from a host thread of
its own, which the render pass starts once the product is the oldest product
not finished and stops once the merge is done. Every few hundred milliseconds
the display's thread asks the devices for copies of their films, as a
periodic checkpoint does
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md), and each device,
after the batch it is rendering, copies its film and its count of passes
into host memory, from its own thread: a GPU through a device-to-host copy.
The display's thread then merges the copies as the merge above does and
hands the whole data window to the display, which shows the mean of the
samples rendered so far: a noisy image that clears as the passes go. Nothing
the devices run waits for the display: a slow or lost display delays only
its own thread, and costs each device one copy of its film per request,
never one per batch. A device that nothing asks copies no film until the
merge.

## Progress

The progress of a product counts the passes rendered over its samples per
pixel. Each device adds the passes of a batch to it when the batch is
rendered.

## Each sample counts for its own pixel

The pixel filter is sampled, not splatted: each sample's position within its
pixel follows the filter's distribution, and the sample counts with weight 1
for that pixel only. A pixel's value is the mean of its samples. No sample
writes to a neighboring pixel, so a batch updates each pixel's mean on its
own and the merge needs only the counts as weights.

## Adaptive sampling, later

A pass renders every pixel. Adaptive sampling, which stops a pixel once its
estimate has converged, is left to a later decision. This one keeps its
way open: a pass would cover only the pixels, or blocks of pixels, still
active, from a mask of active pixels, and the film would hold a count of
samples per pixel instead of one per device. The running mean and the
weighted merge work unchanged with counts per pixel.

## One counter on the coordinator

In a distributed render (docs/adr/0035-only-the-render-node-renders.md) the
devices that share a product frame are on several render nodes, and no
counter in host memory reaches them all. The one counter of each product
frame is then the coordinator's, in a ledger of where each of its passes is
(include/umbra/coordinator/pass_ledger.h): not yet handed out, held by a
render node, returned by one lost or gone, or folded into the coordinator's
film. A render node asks for passes, and the coordinator cuts it a block of
consecutive passes from the counter, returned passes first; the render
node's devices take their batches from its blocks as they would from a
counter of their own. A pass leaves the ledger once a film that holds it
has folded, so a pass is rendered once whichever render node renders it,
and the image is still the mean of every pass, up to the rounding of the
fold. A run resumed from its checkpoint
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md) starts each product
frame's ledger with the checkpoint's passes folded, so that its counter
hands out only the others, as a local run's resumed counter does.

## Considered options

- **Tiles of 64×64 pixels from one counter**, as before
  (docs/adr/0014-frames-render-in-tiles-from-one-counter.md). Each tile is
  final when rendered and the merge only copies, but the image appears tile
  by tile and how many samples a pixel gets is fixed before it renders.
- **Equal static shares of the passes, one per device.** The image would be
  identical bit for bit with several devices, but the fastest device would
  wait for the slowest: a GPU and a CPU differ by an order of magnitude or
  more.
- **One pass per batch, rendered pass by pass.** Each sample would read and
  write the film, so the traffic to memory would grow with the samples per
  pixel.
- **float32 or float64 sums in the film.** A float32 sum loses precision at
  thousands of samples; a float64 sum doubles every film.
- **Devices adding their passes straight into the render buffers.** Devices
  would write host memory, across sockets and the PCIe bus, on every batch,
  under a lock or atomics, while the others render.
- **Tiles crossed with ranges of samples.** It would split both, at the
  cost of a merge that adds overlapping tiles and a counter over two
  dimensions, with nothing yet that needs both.

## Consequences

- The image appears whole from the first batch and clears as the passes go,
  on a display and in the progress alike.
- The only data devices share while a product renders is one counter,
  touched once per batch.
- With one device the image is identical bit for bit from run to run. With
  several, the passes each device renders change from run to run, so the
  image is identical up to rounding.
- Each device's film is as large as the data window, so host memory holds
  the window once per CPU device, and each GPU holds it once; with a
  display, host memory also holds a copy of every device's film, and every
  request of the display copies each film across the PCIe bus or between
  nodes.
- The render buffers are written once per product, by the merge.
- Since every sample weighs 1, the pixel filter must be non-negative: a
  filter with negative lobes would need signed weights.
- The tile queue, its flags and the tiles' windows go; how evenly devices
  finish depends on each kind of device's batch size.
