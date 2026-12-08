# Adaptive sampling decides at pass boundaries

This decision revises
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md, under
which a sample pass is one sample of every pixel, and settles what it left
to a later decision: how pixels stop once they have converged (#233). Its
counts of samples per pixel are built by
docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md, before
the mask that needs them.

It is decided and not built: every pixel takes every pass of its product.

Adaptive sampling stops sampling a pixel once its estimate has converged, so
that samples go where the image is still noisy. Whether a pixel has
converged depends on the samples it holds. If each device, or each render
node, decided from the samples it happened to hold, the pixels that stop,
and when, would depend on which machine rendered which pass and how fast:
two runs of the same stage would stop different pixels at different passes,
and their images would differ by more than rounding. That would break what
sample passes give umbra: a frame rendered again matches its neighbours of
the sequence, a region rendered again matches the frame it is patched into,
a resumed run matches one that ran through, and the tests compare images.

## The decision

- **The coordinator decides, at fixed passes.** A product's passes are cut
  into stages at fixed pass numbers, the same for every run: the decision
  points. At each one, once every pass before it has folded into the
  coordinator's film, the coordinator computes the mask of the pixels still
  active from that film, and only then hands out the passes after it.
- **The mask depends only on the passes before it.** It is a function of
  the film of passes `[0, N)`, which is the same, to rounding, whatever
  rendered them. The passes from `N` to the next decision point render only
  the active pixels, so the image converges the same way in every run.
- **Convergence is measured by the variance the film already holds**
  (docs/adr/0043-films-hold-means-of-squares-and-ranked-coverage.md, #616).
- **A pass covers the active pixels only.** Each film holds a count of
  samples per pixel instead of one per film; the running mean and the merge
  weighted by counts work unchanged with counts per pixel, as ADR 0021
  foresaw.
- **The mask travels with the blocks.** A render node receives the mask of
  a stage with its first block of that stage; devices take passes as
  before, and skip the pixels the mask has stopped.
- **`samplesPerPixel` becomes a maximum**, reached by the pixels that never
  converge.

The convergence criterion, its threshold and minimum of samples, the
spacing of the decision points, and whether the mask is per pixel or per
block of pixels, are #233's to settle.

## Consequences

- Each decision point is a barrier: the coordinator waits for every pass
  before it to fold before it hands out the next. Decision points spaced
  geometrically, at 16, 32, 64… passes, keep the barriers few and the
  idle time small. A device that decided alone would save a little more
  and lose the agreement between runs.
- A checkpoint holds the counts per pixel; the mask is not stored, because
  a resumed run computes it again from the same film.
- Progress and the display report a partly converged image by the share of
  pixels still active as well as by passes.
- A suspend, by SIGTERM from a scheduler whose time for the run is up
  (docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md), and
  the convergence of every pixel are two ways a run ends early; a suspended
  run resumes at the stage it was in.
