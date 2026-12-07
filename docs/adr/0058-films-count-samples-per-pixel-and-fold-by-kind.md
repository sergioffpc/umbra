# Films count samples per pixel, and each var folds by its kind

This decision revises
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md, under
which a film holds one count of passes, the weight of every merge of it,
and docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md, whose checkpoint
holds the means of each var. It builds now the layout that
docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md,
docs/adr/0044-adaptive-sampling-decides-at-pass-boundaries.md and
docs/adr/0051-deep-pixels-hold-ranked-surfaces.md need, before Cryptomatte
(#574), deep pixels (#588), variance (#616) and adaptive sampling (#233)
build on it (#661).

Until now a film was planes of float32 running means and one count of
passes for the whole film. A device's film, a render node's partial film,
the coordinator's fold and the checkpoint all took any float of a film as a
mean that folds alone, weighted by that one count, and a partial film's
chunks could end anywhere. Two things the later decisions need break that:

- Ranked entries, Cryptomatte's K pairs of an ID and its coverage and a deep
  pixel's K surfaces, fold per pixel across several floats: two films fold
  by matching keys and keeping the K highest, so no fold may split a
  pixel's floats.
- Adaptive sampling stops sampling some pixels, so the pixels of one film
  hold different counts of samples, and a film's count of passes no longer
  weighs every pixel.

Once checkpoints of a layout exist, changing it again breaks them; the
change is cheap while only means exist.

## The decision

- **A film holds a count of samples per pixel.** Its first plane is the
  count plane, one float32 per pixel of the data window, the number of
  samples the pixel's means average; the vars' planes follow it. Every fold
  and merge of two films weighs each pixel by its own counts, n and m, as
  μ + (x − μ)·m / (n + m), and the pixel's count becomes n + m. This holds
  for a device's film, the host's films a device hands over, a render
  node's partial film, the coordinator's two films and the checkpoint.
- **The count is a whole number in a float32**, exact up to 2²⁴ samples per
  pixel: a product of more has no film and is refused. A film that holds no
  pass counts 0 in every pixel whatever its count plane holds, so a device
  clears nothing between products or after a hand-over; the coordinator
  zeroes its count plane as a frame starts.
- **Each var declares its fold kind** in `render`'s layout
  (`render::BufferSlot`, from its source's row of `kRenderVars`): a running
  mean, or ranked entries. The film's planes carry it (`device::FilmPlane`),
  and every fold dispatches on it (`device::FoldPixels`). Every var today is
  a mean; no fold of ranked entries exists yet, so a film of a var of ranked
  entries is refused until #574 gives it its fold.
- **A partial film's chunks end on a pixel.** Its count plane goes first,
  then the vars' planes, and each chunk ends on a pixel of the plane it ends
  in, a pixel larger than a chunk going alone; the coordinator refuses a
  chunk that ends within one. A pixel's count reaches the coordinator
  before any of its means, so the fold of its means knows m: the
  coordinator's second film holds n + m, and m is it less the current
  film's n, with no third buffer.
- **The checkpoint keeps the counts.** Each product has one more part,
  `umbra:samples`, its count plane; a checkpoint without it is not resumed.
  Checkpoints written by earlier builds are not resumed, as a checkpoint of
  another build of umbra already is not.

## Consequences

- Every film, partial film and checkpoint takes one float more per pixel:
  a quarter more than a film of one RGBA var, an eleventh more than one of
  a color, an albedo, a depth and a normal. The coordinator's two films per product
  grow alike.
- Images rendered today come out the same, up to rounding: every pixel of
  a film still holds every pass of it, so each pixel's count is the film's
  passes.
- A device's kernel reads and writes its pixel's count, and nothing else
  changes on the hot path.
- ADR 0044's mask, ADR 0043's Cryptomatte and second moments, and ADR
  0051's deep pixels add their planes and folds without changing the
  layout, the wire or the checkpoint again: a var's fold kind and the
  counts are already there.
