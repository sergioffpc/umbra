# Films hold means of squares and ranked coverage

This decision revises
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md, under
which every render var is the mean of its samples. It is revised by
docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md, under
which every fold weighs each pixel by its own count of samples rather than
by passes, a Cryptomatte var declares that it folds as ranked entries, and
no chunk of a partial film splits a pixel's entries.

It is decided and not built: a film holds the mean of each var's samples
alone, and umbra renders no variance and no Cryptomatte var.

A film holds, for every render var of a product, the running mean of each
pixel's samples with the number of passes behind it (ADR 0021). That is what
makes the films of devices, of render nodes
(docs/adr/0035-only-the-render-node-renders.md) and of a checkpoint
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md) fold into one, weighted
by their passes, whichever machine rendered which pass. Two render vars do
not look like means at first: a pixel's variance (#616) and its Cryptomatte
coverage (#574). This decision keeps them means, so that everything that
folds a film folds them too.

## Variance: the mean of the squares

A var whose variance is asked for holds, beside the mean of its samples
`E[x]`, the mean of their squares `E[x²]`, a running mean like any other,
folded the same way. The variance is computed only when the film is
written: `Var[x] = E[x²] − E[x]²`, and the relative variance
`Var[x] / E[x]²`. The variance of the pixel's mean is that over the number
of samples, which the film also holds.

## Cryptomatte: the K IDs of highest coverage

Cryptomatte gives each object or material an ID, a hash of its name, and
writes for each pixel the IDs it holds, ranked by coverage, the share of the
pixel's samples that met each ID first. That coverage is a mean: the mean,
over the samples, of 1 when a sample met the ID and 0 otherwise.

- Each Cryptomatte var holds, per pixel, a fixed number K of pairs, an ID
  and its coverage, ranked by coverage. K is fixed for the product, so the
  film is allocated at the commit and nothing grows while a product renders
  (docs/adr/0003-no-allocations-on-the-hot-path.md).
- A batch of passes updates a pixel's pairs as a running mean does: the
  coverage of each ID the batch met is folded in, an ID the batch did not
  meet keeps its coverage scaled by the passes, and the pixel keeps the K
  pairs of highest coverage.
- Two films fold pixel by pixel: the coverages of the same ID are combined
  weighted by their passes, and the K highest are kept. Ties are broken by
  ID, so the result does not depend on which film came first.
- K is 6 by default, the Cryptomatte specification's usual depth.

## Consequences

- The film, its fold, the partial films of a cluster and the checkpoint
  carry more channels, and no other rule: each is still a mean weighted by
  passes. A var that asks for neither costs nothing.
- `E[x²] − E[x]²` in float32 loses precision where the variance is small
  next to the mean, in a pixel close to converged: the variance there is
  known to about 1e-7 of `E[x²]`. That is enough to tell where an image is
  still noisy, which is what #616 and #233 need; an exact second moment
  folded by Chan, Golub and LeVeque's parallel algorithm stays possible if
  a use needs more.
- A pixel that more than K IDs reach loses the coverage of the smallest:
  what one film dropped cannot be restored when it is folded with another,
  so above K the coverage of the dropped IDs depends on how the passes were
  split between films. Below K the fold is exact. Cryptomatte's own
  renderers accept the same limit; a larger K costs memory and channels.
- What the vars are named in UsdRender, and how many pairs a product asks
  for, are #574's and #616's to settle.
