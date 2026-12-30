# Adaptive sampling decides at pass boundaries

Superseded by
docs/adr/0097-adaptive-sampling-is-decided-by-the-holder-of-a-zone.md. The
device that holds a zone decides where its pixels stop. The coordinator node
computes no mask, and no pass is a barrier.

Revised by
docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md: the device that
holds a part of the image decides where it has converged, every 16 passes. The
coordinator computes no mask, and the decision points are no barriers.

This decision revises
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md, under
which a sample pass is one sample of every pixel. It settles what ADR 0021
left to a later decision: how pixels stop once they have converged (#233).
docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md builds its
counts of samples per pixel, before the mask that needs them.

It is decided and not built. Every pixel takes every pass of its product.

Adaptive sampling stops sampling a pixel once its estimate has converged.
Samples then go where the image is still noisy. Whether a pixel has
converged depends on the samples it holds. Suppose each device, or each
render node, decided from the samples it happened to hold. Then the pixels
that stop, and when, would depend on which machine rendered which pass, and
how fast. Two runs of the same stage would stop different pixels at
different passes. Their images would differ by more than rounding. That
would break what sample passes give umbra:

- a frame rendered again matches its neighbors of the sequence;
- a region rendered again matches the frame it is patched into;
- a resumed run matches one that ran through;
- the tests compare images.

## The decision

- **The coordinator decides, at fixed passes.** A product's passes are cut
  into stages at fixed pass numbers, the same for every run. These pass
  numbers are the decision points. At each one, the coordinator:
  1. waits until every pass before it has folded into the coordinator's
     film;
  2. computes, from that film, the mask of the pixels still active;
  3. only then hands out the passes after it.
- **The mask depends only on the passes before it.** It is a function of
  the film of passes `[0, N)`. That film is the same, to rounding, whatever
  rendered the passes. The passes from `N` to the next decision point
  render only the active pixels. So the image converges the same way in
  every run.
- **Convergence is measured by the variance the film already holds**
  (docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md, #616).
- **A pass covers the active pixels only.** Each film holds a count of
  samples per pixel instead of one per film. The running mean and the
  merge weighted by counts work unchanged with counts per pixel, as ADR
  0021 foresaw.
- **The mask travels with the blocks.** A render node receives the mask of
  a stage with its first block of that stage. Devices take passes as
  before, and skip the pixels the mask has stopped.
- **`samplesPerPixel` becomes a maximum.** The pixels that never converge
  reach it.

Issue #233 settles the rest:

- the convergence criterion, its threshold and its minimum of samples;
- the spacing of the decision points;
- whether the mask is per pixel or per block of pixels.

## Consequences

- Each decision point is a barrier. The coordinator waits for every pass
  before it to fold before it hands out the next. Decision points spaced
  geometrically, at 16, 32, 64… passes, keep the barriers few and the idle
  time small. A device that decided alone would save a little more, and
  lose the agreement between runs.
- A checkpoint holds the counts per pixel. The mask is not stored, because
  a resumed run computes it again from the same film.
- Progress and the display report a partly converged image by passes, and
  also by the share of pixels still active.
- A run ends early in two ways:
  - a suspend, by SIGTERM from a scheduler whose time for the run is up
    (docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md);
  - the convergence of every pixel.

  A suspended run resumes at the stage it was in.
