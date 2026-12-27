# A product renders in a short sweep and a long one

This decision revises four others:

- docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md. The
  devices share the image of a product, and no longer its passes. Their
  counter counts image tiles.
- docs/adr/0044-adaptive-sampling-decides-at-pass-boundaries.md. The device
  that renders a part of the image decides where it has converged. The
  coordinator computes no mask.
- docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md. A
  thread of a CPU device keeps its image tile for all the passes of a sweep,
  and not for those of a batch of 100 ms.
- docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md.
  Its limits hold, and count image tiles where they counted passes.

It is decided and not built.

Two words are kept apart here. An **image tile** is a square of pixels that a
CPU thread renders. A **texture tile** is a block of texels that a texture
cache reads from a file.

## Why

The textures of a film scene do not fit in memory. A device keeps the texture
tiles it used last in a cache, and reads the others from files. Those reads
are what umbra wants fewest of.

Under ADR 0021, a device renders a few passes of the whole image, then a few
more. Every time it goes over the image, it needs the texture tiles of the
whole image again. A cache smaller than those has dropped them since.

A thread that renders every pass of an image tile before it moves on needs the
texture tiles of that image tile once. The next image tile lies beside it, and
shares many of them.

A prototype counted the reads (#1406). It rendered the Moana Island Scene at
3840 × 1608 and 256 passes, on 64 threads, and replayed its texture requests
through simulated caches. These are the texture tiles read, in thousands, by
the size of the cache:

| Order | 8 MB | 32 MB | 64 MB | 128 MB | 256 MB |
| --- | ---: | ---: | ---: | ---: | ---: |
| ADR 0021, batches of 1 pass | 53,632 | 39,652 | 29,983 | 5,426 | 329 |
| ADR 0021, batches of 4 passes | 27,800 | 19,193 | 14,296 | 6,689 | 329 |
| **A sweep of 16 passes, then one of 240** | 2,235 | 832 | **632** | 572 | 329 |
| One sweep of 256 passes | 1,676 | 489 | 360 | 329 | 329 |

The last two take image tiles of 16 × 16 pixels, row by row.

- **The two sweeps read 47 times less** than batches of one pass, with 64 MB.
  They read 24 times less with 8 MB.
- **The passes hardly matter to one sweep.** With 64 MB, one sweep of
  image tiles of 32 × 32, in Hilbert order, reads 318 thousand at 16 passes and
  449 thousand at 1024. The order of
  ADR 0021 reads 1,898 thousand at 16, and 29,983 thousand at 256.
- **A cache that holds the whole frame makes the order irrelevant.** This frame
  touches 192 MB of texture tiles. The gain is for frames that touch more than
  the cache holds.

## The decision

### Two sweeps over the image

A **sweep** goes once over the image of a product. Each image tile takes all the
passes of the sweep before its thread moves on. A product renders in two:

```text
 passes   0        16                                          N
          ├────────┼───────────────────────────────────────────┤
           short    long sweep: each image tile goes on to N,
           sweep    or stops where it has converged
```

1. **The short sweep** renders the first 16 passes. It shows the whole image
   early. It also samples the whole scene, from which path guiding can learn
   before the long sweep (#1417).
2. **The long sweep** renders the rest. It starts once the short sweep has
   folded into the coordinator's film.

A product of 32 passes or fewer renders in one sweep. The number of passes is
free: 16, 256 and 1024 render in the same two sweeps.

### The devices take image tiles from one counter

- The image tiles of a product are numbered row by row. The counter holds the
  next image tile that no device has taken, and starts again at each sweep.
- A device takes a **zone**: consecutive image tiles, which are neighbors in the
  image. So the textures of a device's cache are those of its part of the image.
- The coordinator hands out zones to the render nodes as it handed out blocks of
  passes, sized by each render node's rate
  (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md). The devices of
  a render node take smaller zones from them.
- The limits of ADR 0078 size a zone, with the time of an image tile in place of
  the time of a pass.
- **At the end of a sweep, idle threads split the image tiles that are left**
  into blocks of 8 × 8 pixels. The split is by pixels, and never by passes, so
  the passes of a pixel are always rendered in order.

A zone has one holder at a time. So the passes a pixel holds are always the
first ones, `[0, n)`, and its count of samples says which
(docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md). A film needs
no list of the passes it holds.

### A step of 16 passes

A thread renders an image tile in steps of 16 passes. The sampler's samples are
spread evenly in each group of 16. A step ends at a multiple of 16, or at the
last pass. After a step, a thread may do three things, and it then goes on with
the same image tile:

- it stops the pixels that have converged, as below;
- it pauses while the device copies its film, for a partial film, the display
  or the checkpoint;
- it gives its image tile back, when the run suspends.

So a film may hold image tiles that are not finished. A thread that waits for
the others waits for one step at most.

### The holder of a zone decides where it stops

ADR 0044 gave the decision to the coordinator because a device held a part of
the samples of each pixel, and which part changed from run to run. The holder of
a zone renders all of them from pass 16 on, in order. So it decides alone, and
two runs still stop the same pixels at the same passes, up to rounding:

- **The error is measured in each pixel, and decided for each block of 8 × 8.**
  A few samples may miss a small light, and call a noisy pixel converged. Its
  neighbors make that less likely. A block stops once all of its pixels have
  converged.
- **It is decided at multiples of 16 passes**, from a minimum of passes on.
- **A block that has not converged goes on to `samplesPerPixel`.** umbra does not
  give up early on a pixel that would not converge by then.
- A wave takes the pixels of the blocks still going, and fills itself with the
  next passes of the same step.
- **A zone of the long sweep comes with the estimates of the passes before it**,
  the numbers that the criterion reads. The device keeps them apart from its
  film, which starts again from zero after each hand-over.

Nothing waits for the whole image. Under ADR 0044 each decision point was a
barrier for every device, at 16, 32, 64… passes. Here the end of the short sweep
is the only one.

Issue #233 settles the criterion, its threshold and its minimum of passes.

### A lost zone, and a checkpoint

- When a render node or a GPU is lost, its zones go to another. The coordinator's
  film says how many passes each pixel holds, and the new holder goes on from
  there.
- A checkpoint holds the counts of samples per pixel, as it does now. A resumed
  run hands out the image tiles that are not finished. It decides again whether a
  block has converged, from the same estimates.
- A run may stop every pixel at a given pass, and another may go on from it
  (#1416). Each such stop adds a sweep.

### A GPU

A GPU holds each texture whole in its memory, so the order costs it no reads. It
takes larger zones, and fills its wave with the image tiles and the passes of a
step. It decides where blocks stop after each step, as a CPU does.

## Considered options

- **Batches of 4 passes over the whole image.** They read 2.1 times less than
  batches of one, and the sweeps gain far more.
- **One sweep alone.** It reads the least. But the whole image is not seen until
  the end, and path guiding would have nothing to learn from. The short sweep
  costs 1.8 times the reads at 64 MB.
- **More sweeps**, with stops at 16, 64 and 256 passes or at 16, 32, 64 and 128.
  They read 2.5 and 4 times as much as one sweep, with image tiles of 32 × 32
  in Hilbert order at 64 MB.
  Once each zone decides for itself, adaptive sampling needs no more of them.
- **Hilbert order**, a path through the image that keeps close to where it was.
  With the two sweeps and the texture tiles of the scene's files, rows read 27%
  less at 8 MB and 11% less at 64 MB, and 2% more at 128 MB. With texture tiles
  of 64 KiB, Hilbert order reads less: 50 thousand against 108 thousand at 64 MB.
  Rows are also simpler, and a zone of rows is a band of the image.
- **Larger image tiles.** At 8 MB, the two sweeps read 3.8 times more with 32 × 32
  pixels than with 16 × 16. From 32 MB on, they read about the same. Small image tiles also end a sweep sooner.
- **Deciding for each pixel alone.** It stops more pixels, and leaves the ones
  whose few samples all missed the light.

## Consequences

- A display shows the whole image after the short sweep. It then clears from the
  top down, and no longer everywhere at once.
- **Image tiles do not cost the same**, as passes did. Sky is fast, and foliage
  is slow. The time of an image tile is a rougher guess than the time of a pass,
  so zones get smaller towards the end of a sweep.
- The short sweep ends with one more wait for the last film, like the end of a
  frame. A short render feels it most.
- The ledger, the counter, the feed of a render node, the batch and the protocol
  count image tiles. The pass ranges of a film and of the protocol go.
- An image is the same up to rounding from run to run, as before.
- The figures are of one outdoor scene, where about 85% of the texture requests
  come from camera rays. An interior, where light bounces more, is to be measured
  before the sizes are final: the 16 passes, the image tile and the row order are
  constants, tuned by measurement.
