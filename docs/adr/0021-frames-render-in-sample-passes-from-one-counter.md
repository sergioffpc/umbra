# A frame is rendered in sample passes that devices take from one counter

Superseded by
docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md. The devices
share the image of a product, in zones of image tiles, and not its passes. ADR
0094 restates what stands of this decision: what a sample pass is, the one
counter, and the ledger of the coordinator node.

This decision supersedes
docs/adr/0014-frames-render-in-tiles-from-one-counter.md and
docs/adr/0015-tiles-reach-the-render-buffers-as-they-finish.md. It settles
again how the work of a render product is split between the devices of a
render. docs/adr/0004-render-devices.md left that open.
docs/adr/0013-devices-render-from-their-own-memory.md restricts what
devices share after the commit to the commit and the merge of their films.
This decision adds one more thing they share: one counter while a render
product renders.

Later decisions revise this one:

- docs/adr/0027-devices-run-one-frame-ahead.md. A device that runs out of
  passes of a frame starts the next one, and each render product has a
  counter of its own. ADR 0027 is superseded by
  docs/adr/0036-frames-render-one-after-another.md, under which frame N+1
  starts only once frame N is folded.
- docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md. A product resumed
  from a checkpoint has a counter that hands out only the passes the
  checkpoint does not hold, rather than starting at zero. A device hands
  the host its film with the ranges of the passes it holds, besides its
  count.
- The distributed render of docs/adr/0035-only-the-render-node-renders.md,
  as **One counter on the coordinator** below says. In a distributed render
  the coordinator owns the counter of each product frame. The coordinator
  hands its passes out in blocks to render nodes. It keeps them in a ledger
  until a film of them has folded. It seeds the ledger from the checkpoint
  a run resumes from.
- docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md. A var's
  variance is held as the mean of its squares. A Cryptomatte var is held as
  the K IDs of highest coverage. Each is still a mean weighted by passes.
- docs/adr/0044-adaptive-sampling-decides-at-pass-boundaries.md. A pass
  covers only the pixels still active, from a mask the coordinator computes
  at fixed passes. Films count samples per pixel.
- docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md. Every
  film holds a count of samples per pixel, as its first plane. That count is
  the weight of every merge and fold of the film, instead of one count of
  passes per film. Each var declares how its plane folds. A partial film's
  chunks end on a pixel.
- docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md. A batch
  lasts about 100 ms. Its size follows the time its device measures per pass,
  rather than a constant per kind of device. A CPU device renders a batch one
  image tile at a time. An image rendered by one device is the same up to
  rounding from run to run, no longer bit for bit.
- docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md. The devices
  share the image of a product, and not its passes. Their counter counts image
  tiles. A thread renders an image tile through all of its passes before it takes
  the next.

umbra's render pass renders a frame one render product at a time. Each product
has its camera, its image, its render vars and its samples per pixel. Until this
decision, a product's data window was split into image tiles of 64×64 pixels
that devices took from one counter. Splitting the pixels makes every device's
work a part of the image, final when it is rendered. But it fixes the order in
which the image appears. It also leaves no room to decide, as the render goes,
how many samples a pixel still needs. This decision splits the samples instead.

## One counter of sample passes per render product

A sample pass is one sample of every pixel of a product's data window. The
passes of a product are numbered from zero to its samples per pixel. The
number of a pass is the index of the sample it draws in every pixel: pixel
`p` in pass `s` draws sample `s` of `p`'s sequence
(include/umbra/sampling/sampler.h). So which device renders a pass does not
change what the pass computes.

Every device of the render takes passes from one atomic counter, which
holds the next pass to render. The render pass resets the counter to zero
for each product. It keeps the counter in host memory, on a cache line of
its own. A thread of the host drives each device:

1. The thread takes a batch of consecutive passes with one `fetch_add` of
   the batch's size.
2. The device renders the batch.
3. The thread takes the next batch, until the counter reaches the product's
   samples per pixel.

The last batch is cut at that number, so a product renders exactly the
samples it asks for. A GPU's kernels never read the counter. Its host
thread does.

Each kind of device has its own batch size, a constant chosen to fill its
hardware:

- A CPU device takes a few passes. It spreads each batch over the pixels
  across the threads of its arena.
- A GPU takes enough passes for one launch to run for a few tens of
  milliseconds.

Measurement tunes the constants. A device that renders faster takes more
batches. So the faster devices render more of the samples, and umbra does
not measure their speeds during the render.

A batch is rendered pixel by pixel. A pixel draws all the samples of the
batch, accumulates them in registers, and updates its value in the film
once. A batch thus reads and writes the film once per pixel, not once per
sample.

The counter is the only data the devices share while a product renders.
Each device touches it once per batch, outside the hot path. No sample,
path or pixel reads it.

## Films hold running means

Each device renders into a film of its own, in its own memory. For a CPU
device that memory is on its node. For a GPU it is the GPU's memory. A film
covers the whole data window, in float32, for every render var of the
product. For each var it holds the running mean of the samples the device
has rendered. It also holds the number of passes the device has rendered.

A batch of `m` samples whose mean is `x` updates a pixel's mean `μ` of `n`
samples to `μ + (x − μ)·m / (n + m)`. A running mean keeps the film's size.
It stays accurate at any number of samples, where a float32 sum loses
precision as it grows. The device keeps its film across the products and
frames of a render. It reallocates the film only between products, when a
data window or its vars need more than the film holds.

Every render var is the mean of its samples, as it was in image tiles: color,
albedo, normal and depth alike. A pixel's value converges to the same value
whatever device rendered its samples.

## The merge

A device finishes when the counter is exhausted and it has rendered its
last batch. It then hands its film and its count of passes to the host,
from its own thread. A GPU does so through a device-to-host copy. Once
every device has returned, the render pass's thread merges the films into
the render buffers, var by var. Each pixel's value is the mean of the
devices' means, weighted by their counts.

The thread merges the devices in a fixed order, the order of the render's
devices. So the same devices with the same counts give the same values. A
device that took no pass is left out. The product is rendered when the
merge is done. The denoiser then runs on the merged buffers, as before.

## The display

A display, when the render has one, shows the product from a host thread
of its own. The render pass starts that thread once the product is the
oldest product not finished. It stops the thread once the merge is done.

Every few hundred milliseconds, the display's thread asks the devices for
copies of their films, as a periodic checkpoint does
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). Each device finishes
the batch it is rendering. It then copies its film and its count of passes
into host memory, from its own thread. A GPU does so through a
device-to-host copy. The display's thread merges the copies as the merge
above does. It hands the whole data window to the display. The display
shows the mean of the samples rendered so far: a noisy image that clears as
the passes go.

Nothing the devices run waits for the display. A slow or lost display
delays only its own thread. It costs each device one copy of its film per
request, never one per batch. A device that nothing asks copies no film
until the merge.

## Progress

The progress of a product counts the passes rendered over its samples per
pixel. Each device adds the passes of a batch to it when the batch is
rendered.

## Each sample counts for its own pixel

The pixel filter is sampled, not splatted. Each sample's position within
its pixel follows the filter's distribution. The sample counts with weight
1 for that pixel only. A pixel's value is the mean of its samples. No
sample writes to a neighboring pixel. So a batch updates each pixel's mean
on its own, and the merge needs only the counts as weights.

## Adaptive sampling, later

A pass renders every pixel. Adaptive sampling stops a pixel once its
estimate has converged. It is left to a later decision. This decision keeps
its way open:

- A pass would cover only the pixels, or blocks of pixels, still active,
  from a mask of active pixels.
- The film would hold a count of samples per pixel instead of one per
  device.

The running mean and the weighted merge work unchanged with counts per
pixel.

## One counter on the coordinator

In a distributed render (docs/adr/0035-only-the-render-node-renders.md),
the devices that share a product frame are on several render nodes. No
counter in host memory reaches them all. So the coordinator owns the one
counter of each product frame. The counter lives in a ledger of where each
of its passes is (include/umbra/coordinator/pass_ledger.h). A pass is in
one of four places:

- not yet handed out;
- held by a render node;
- returned by a render node that is lost or gone;
- folded into the coordinator's film.

A render node asks for passes. The coordinator cuts it a block of
consecutive passes from the counter, returned passes first. The render
node's devices take their batches from its blocks, as they would from a
counter of their own.

A pass leaves the ledger once a film that holds it has folded. So a pass is
rendered once, whichever render node renders it. The image is still the
mean of every pass, up to the rounding of the fold.

A run can resume from its checkpoint
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). It then starts each
product frame's ledger with the checkpoint's passes folded. Its counter
hands out only the others, as a local run's resumed counter does.

## Considered options

- **Image tiles of 64×64 pixels from one counter**, as before
  (docs/adr/0014-frames-render-in-tiles-from-one-counter.md). Each image tile is
  final when rendered, and the merge only copies. But the image appears one
  image tile at a time. How many samples a pixel gets is fixed before it
  renders.
- **Equal static shares of the passes, one per device.** The image would be
  identical bit for bit with several devices. But the fastest device would
  wait for the slowest. A GPU and a CPU differ by an order of magnitude or
  more.
- **One pass per batch, rendered pass by pass.** Each sample would read and
  write the film. So the traffic to memory would grow with the samples per
  pixel.
- **float32 or float64 sums in the film.** A float32 sum loses precision at
  thousands of samples. A float64 sum doubles every film.
- **Devices adding their passes straight into the render buffers.** Devices
  would write host memory on every batch, across sockets and the PCIe bus.
  They would do so under a lock or atomics, while the others render.
- **Image tiles crossed with ranges of samples.** It would split both. The cost
  is a merge that adds overlapping image tiles and a counter over two
  dimensions. Nothing yet needs both.

## Consequences

- The image appears whole from the first batch and clears as the passes go.
  This holds on a display and in the progress alike.
- The only data devices share while a product renders is one counter,
  touched once per batch.
- With one device, the image is identical bit for bit from run to run. With
  several, the passes each device renders change from run to run. So the
  image is identical up to rounding.
- Each device's film is as large as the data window. Host memory holds the
  window once per CPU device, and each GPU holds it once. With a display,
  host memory also holds a copy of every device's film. Every request of
  the display copies each film across the PCIe bus or between nodes.
- The merge writes the render buffers once per product.
- Every sample weighs 1, so the pixel filter must be non-negative. A filter
  with negative lobes would need signed weights.
- The image tile queue, its flags and the image tiles' windows go. How evenly
  devices finish depends on each kind of device's batch size.
