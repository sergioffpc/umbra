# Deep pixels hold a fixed number of ranked surfaces

It is decided and not built: umbra writes no deep image.

Revised by docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md:
a deep var declares that it folds as ranked entries, its entries are
weighted by each pixel's count of samples rather than by passes, and no
chunk of a partial film splits a pixel's entries.

A deep OpenEXR image holds, per pixel, a list of samples, each with its
depth, front and back, its color and its opacity (#588). Compositing then
merges renders by depth, a character with fog rendered apart, without the
holdouts a flat image needs.

A list per pixel that grows with what a pixel's samples meet breaks two of
umbra's decisions: nothing grows while a product renders
(docs/adr/0003-no-allocations-on-the-hot-path.md), and every render var is
a running mean that the films of devices, render nodes and a checkpoint
fold weighted by their passes, whichever machine rendered which pass
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
Cryptomatte met the same two, and
docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md answered
them with a fixed number of entries ranked by coverage. Deep pixels take
the same answer.

## The decision

- **A deep pixel holds K entries.** Each entry is keyed by the instance a
  sample met and the depth interval it met it in, so the samples of one
  surface in a pixel fall into one entry. The depth intervals are fixed
  for the product, the same for every run.
- **Each entry holds means.** Its coverage, the share of the pixel's
  samples that met it, and, over those samples, the mean of its color, its
  opacity and its front and back depths, each a running mean weighted as
  ADR 0043 weights a Cryptomatte coverage.
- **Entries fold as Cryptomatte's do.** The entries of the same key are
  combined weighted by their passes and coverage, and the pixel keeps the K
  of highest coverage, ties broken by key, so the result does not depend on
  which film came first.
- **K is fixed per product**, and the deep film is allocated at the
  commit.
- **A volume is cut into the same depth intervals**, each interval of a
  medium one entry, holding what the medium adds and absorbs over it.

## Consequences

- A deep pixel loses the entries of least coverage once more than K
  surfaces reach it, such as a strand of hair behind many others; above K,
  what is lost depends on how the passes were split between films, as for
  Cryptomatte. Below K the fold is exact.
- A deep film costs K entries of about eight floats per pixel, on every
  device, in the partial films of a cluster and in the checkpoint.
- Samples of one instance within one depth interval merge into one entry,
  so an instance that folds over itself within an interval writes one deep
  sample there.
- K's default, the depth intervals, how UsdRender asks for a deep product,
  and how entries are written as OpenEXR deep samples, are #588's to
  settle.
