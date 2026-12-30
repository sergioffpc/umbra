# Adaptive sampling is decided by the holder of a zone

This decision supersedes
docs/adr/0044-adaptive-sampling-decides-at-pass-boundaries.md, under which the
coordinator node decided which pixels stop, from a mask that it computed at
fixed passes. docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md
first replaced that, under a title about image tiles. ADR 0088 is superseded
too, and this record holds what it said of adaptive sampling.

It is decided and not built (#233). Every pixel takes every pass of its product.

## Why

Adaptive sampling stops sampling a pixel once its estimate has converged.
Samples then go where the image is still noisy. Two runs of one stage have to
stop the same pixels at the same passes, or their images differ by more than
rounding. Then a frame rendered again would not match its neighbors, a resumed
run would not match one that ran through, and the tests could not compare
images.

ADR 0044 gave the decision to the coordinator node for that reason. Under
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md, a device held
a part of the samples of each pixel, and which part changed from run to run.
Only the coordinator node's film held all of them. So every device would wait at
each decision point, at 16, 32, 64… passes, until the film is whole there.

That reason is gone. The holder of a zone renders all the passes of its pixels,
in order (docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md). It
has every sample that the decision needs.

## The decision

The holder of a zone decides alone where its pixels stop. Two runs still stop
the same pixels at the same passes, up to rounding:

- **The error is measured in each pixel, and decided for each block of 8 × 8.**
  A few samples may miss a small light, and call a noisy pixel converged. Its
  neighbors make that less likely. A block stops once all of its pixels have
  converged.
- **It is decided at multiples of 16 passes**, from a minimum of passes on.
- **A block that has not converged goes on to `samplesPerPixel`.** umbra does
  not give up early on a pixel that would not converge by then.
- **A device traces no path for a block that stopped.** The paths that it
  carries at once, its wave, are those of the blocks still going, filled up with
  the next passes of the same step.
- **A zone whose pixels hold passes already comes with their estimates**, as
  after a resume or the loss of a render node. The estimates are the numbers
  that the criterion reads. The device keeps them apart from its film, which
  starts again from zero after each hand-over.
- **Convergence is measured by the variance that the film holds**, as under ADR
  0044 (docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md).
- **A GPU decides where blocks stop after each step**, as a CPU thread does.
- **A resumed run decides again** whether a block has converged, from the same
  estimates. A checkpoint holds the counts of samples per pixel
  (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).

Nothing waits for the whole image, and no decision point is a barrier.

Two things are open:

- Issue #233 settles the criterion, its threshold and its minimum of passes.
- Issue #1505 settles what the ledger counts once blocks stop. A zone's passes
  are counted per image tile, of 16 × 16 pixels, and the blocks of one image
  tile may stop at different passes. It also settles how the estimates of a zone
  travel from the coordinator node to its new holder.

## Considered options

- **The coordinator node decides, from a mask computed at fixed passes** (ADR
  0044). Each decision point is a barrier for every device, and each goes over
  the whole image once more, with its texture reads.
- **More sweeps**, with stops at 16, 64 and 256 passes or at 16, 32, 64 and 128,
  so that a decision sees the whole image. They read several times the texture
  tiles of one sweep
  (docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md has the
  figures). Once each zone decides for itself, adaptive sampling needs none of
  them.
- **Deciding for each pixel alone.** It stops more pixels, and leaves the ones
  whose few samples all missed the light.
- **Several devices for each image tile.** Every decision to stop would wait for
  all of them.

## Consequences

- A film holds image tiles whose blocks stopped at different passes.
- Progress and the display report a partly converged image by passes, and also
  by the share of pixels still active, as under ADR 0044.
- A product ends early once every block of it has converged.
- A zone that changes holder carries the estimates of its pixels, which no
  message carries today.
- The image is the same up to rounding from run to run on one kind of device,
  with adaptive sampling as without.
