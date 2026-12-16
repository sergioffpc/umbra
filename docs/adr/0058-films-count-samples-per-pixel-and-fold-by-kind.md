# Films count samples per pixel, and each var folds by its kind

This decision revises two decisions:

- docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md, under
  which a film holds one count of passes, the weight of every merge of it;
- docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md, whose checkpoint
  holds the means of each var.

It builds now the layout that three decisions need:
docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md,
docs/adr/0044-adaptive-sampling-decides-at-pass-boundaries.md and
docs/adr/0051-deep-pixels-hold-ranked-surfaces.md. It comes before
Cryptomatte (#574), deep pixels (#588), variance (#616) and adaptive
sampling (#233) build on it (#661).

Until now a film was planes of float32 running means, and one count of
passes for the whole film. Four films took any float of a film as a mean
that folds alone, weighted by that one count:

- a device's film;
- a render node's partial film;
- the coordinator's fold;
- the checkpoint.

A partial film's chunks could end anywhere. Two things the later decisions
need break that:

- **Ranked entries fold per pixel across several floats.** Cryptomatte's K
  pairs of an ID and its coverage are ranked entries, and so are a deep
  pixel's K surfaces. Two films fold them by matching keys and keeping the
  K highest. So no fold may split a pixel's floats.
- **Adaptive sampling stops sampling some pixels.** So the pixels of one
  film hold different counts of samples. A film's count of passes no
  longer weighs every pixel.

Once checkpoints of a layout exist, changing the layout again breaks them.
The change is cheap while only means exist.

## The decision

- **A film holds a count of samples per pixel.** Its first plane is the
  count plane: one float32 per pixel of the data window. The count is the
  number of samples the pixel's means average. The vars' planes follow it.
  Every fold and merge of two films weighs each pixel by its own counts, n
  and m, as μ + (x − μ)·m / (n + m). The pixel's count becomes n + m. This
  holds for five films:
  - a device's film;
  - the host's films a device hands over;
  - a render node's partial film;
  - the coordinator's two films;
  - the checkpoint.
- **The count is a whole number in a float32.** It is exact up to 2²⁴
  samples per pixel. A product of more has no film and is refused. A film
  that holds no pass counts 0 in every pixel, whatever its count plane
  holds. So a device clears nothing between products or after a hand-over.
  The coordinator zeroes its count plane as a frame starts.
- **Each var declares its fold kind** in `render`'s layout
  (`render::BufferSlot`, from its source's row of `kRenderVars`). The kind
  is a running mean, or ranked entries. The film's planes carry it
  (`device::FilmPlane`), and every fold dispatches on it
  (`device::FoldPixels`). Every var today is a mean. No fold of ranked
  entries exists yet. So a film of a var of ranked entries is refused until
  #574 gives it its fold.
- **A partial film's chunks end on a pixel.** Its count plane goes first,
  then the vars' planes. Each chunk ends on a pixel of the plane it ends
  in. A pixel larger than a chunk goes alone. The coordinator refuses a
  chunk that ends within a pixel. A pixel's count reaches the coordinator
  before any of its means. So the fold of its means knows m:
  - the coordinator's second film holds n + m;
  - m is that count less the current film's n;
  - no third buffer is needed.
- **The checkpoint keeps the counts.** Each product has one more part,
  `umbra:samples`, its count plane. A checkpoint without it is not resumed.
  Checkpoints written by earlier builds are not resumed, as a checkpoint of
  another build of umbra already is not.

## Consequences

- Every film, partial film and checkpoint takes one float more per pixel.
  That is a quarter more than a film of one RGBA var. It is an eleventh more
  than a film of a color, an albedo, a depth and a normal. The
  coordinator's two films per product grow alike.
- Images rendered today come out the same, up to rounding. Every pixel of a
  film still holds every pass of it, so each pixel's count is the film's
  passes.
- A device's kernel reads and writes its pixel's count. Nothing else
  changes on the hot path.
- Three later decisions add their planes and folds: ADR 0044's mask, ADR
  0043's Cryptomatte and second moments, and ADR 0051's deep pixels. They
  change the layout, the wire and the checkpoint no more. A var's fold kind
  and the counts are already there.
