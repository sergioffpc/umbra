# Deep pixels hold a fixed number of ranked surfaces

It is decided and not built: umbra writes no deep image.

Revised by docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md.
That ADR changes three things:

- A deep var declares that it folds as ranked entries.
- Its entries are weighted by each pixel's count of samples, not by passes.
- No chunk of a partial film splits a pixel's entries.

A deep OpenEXR image holds a list of samples for each pixel. Each sample has
its depth, front and back, its color and its opacity (#588). Compositing
then merges renders by depth. A character and fog can be rendered apart,
without the holdouts a flat image needs.

A pixel's list grows with what its samples meet. Such a list breaks two of
umbra's decisions:

- Nothing grows while a product renders
  (docs/adr/0003-no-allocations-on-the-hot-path.md).
- Every render var is a running mean. The films of devices, render nodes
  and a checkpoint fold it, weighted by their passes, whichever machine
  rendered which pass
  (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).

Cryptomatte met the same two decisions.
docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md answered
them with a fixed number of entries, ranked by coverage. Deep pixels take
the same answer.

## The decision

- **A deep pixel holds K entries.** An entry's key is the instance a sample
  met and the depth interval it met it in. So the samples of one surface in
  a pixel fall into one entry. The depth intervals are fixed for the
  product, the same for every run.
- **Each entry holds means.** An entry holds its coverage: the share of the
  pixel's samples that met it. Over those samples, it also holds the mean
  of its color, its opacity and its front and back depths. Each is a
  running mean, weighted as ADR 0043 weights a Cryptomatte coverage.
- **Entries fold as Cryptomatte's do.** The fold combines the entries of
  one key, weighted by their passes and coverage. The pixel keeps the K
  entries of highest coverage, and the key breaks ties. So the result does
  not depend on which film came first.
- **K is fixed per product**, and the deep film is allocated at the
  commit.
- **A volume is cut into the same depth intervals.** Each interval of a
  medium is one entry. The entry holds what the medium adds and absorbs
  over that interval.

## Consequences

- A deep pixel loses its entries of least coverage once more than K
  surfaces reach it. A strand of hair behind many others is one such case.
  Above K, what is lost depends on how the passes were split between films,
  as for Cryptomatte. Below K the fold is exact.
- A deep film costs K entries of about eight floats per pixel. It costs
  them on every device, in the partial films of a cluster and in the
  checkpoint.
- Samples of one instance within one depth interval merge into one entry.
  So an instance that folds over itself within an interval writes one deep
  sample there.
- #588 settles four things: K's default, the depth intervals, how UsdRender
  asks for a deep product, and how entries are written as OpenEXR deep
  samples.
