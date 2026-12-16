# Films hold means of squares and ranked coverage

This decision revises
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md, under
which every render var is the mean of its samples. It is revised by
docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md. Under ADR
0058:

- every fold weighs each pixel by its own count of samples, rather than by
  passes;
- a Cryptomatte var declares that it folds as ranked entries;
- no chunk of a partial film splits a pixel's entries.

It is decided and not built. A film holds the mean of each var's samples
alone. umbra renders no variance and no Cryptomatte var.

A film holds, for every render var of a product, the running mean of each
pixel's samples. Beside the mean, it holds the number of passes behind it
(ADR 0021). That is what lets films fold into one, weighted by their
passes, whichever machine rendered which pass. The films that fold are
those of devices, of render nodes
(docs/adr/0035-only-the-render-node-renders.md) and of a checkpoint
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). Two render vars do
not look like means at first: a pixel's variance (#616) and its
Cryptomatte coverage (#574). This decision keeps them means. Then
everything that folds a film folds them too.

## Variance: the mean of the squares

A var whose variance is asked for holds two running means. One is the mean
of its samples, `E[x]`. The other is the mean of their squares, `E[x²]`,
folded the same way as any other mean. The variance is computed only when
the film is written:

- the variance is `Var[x] = E[x²] − E[x]²`;
- the relative variance is `Var[x] / E[x]²`.

The variance of the pixel's mean is the variance over the number of
samples. The film also holds that number.

## Cryptomatte: the K IDs of highest coverage

Cryptomatte gives each object or material an ID, a hash of its name. For
each pixel, it writes the IDs the pixel holds, ranked by coverage. An ID's
coverage is the share of the pixel's samples that met that ID first. That
coverage is a mean. It is the mean, over the samples, of 1 when a sample
met the ID and 0 otherwise.

- Each Cryptomatte var holds, per pixel, a fixed number K of pairs. A pair
  is an ID and its coverage, and the pairs are ranked by coverage. K is
  fixed for each var at the commit. So the film is allocated at the commit,
  and nothing grows while a product renders
  (docs/adr/0003-no-allocations-on-the-hot-path.md).
- A batch of passes updates a pixel's pairs as a running mean does:
  - the coverage of each ID the batch met is folded in;
  - an ID the batch did not meet keeps its coverage, scaled by the passes;
  - the pixel keeps the K pairs of highest coverage.
- Two films fold pixel by pixel. The coverages of the same ID are combined,
  weighted by their passes, and the K highest are kept. Ties are broken by
  ID. So the result does not depend on which film came first.
- K is 6 by default, the Cryptomatte specification's usual depth.

## Consequences

- The film, its fold, the partial films of a cluster and the checkpoint
  carry more channels. They follow no other rule: each is still a mean
  weighted by passes. A var that asks for neither costs nothing.
- `E[x²] − E[x]²` in float32 loses precision where the variance is small
  next to the mean. That happens in a pixel close to converged. There, the
  variance is known to about 1e-7 of `E[x²]`. That is enough to tell where
  an image is still noisy, which is what #616 and #233 need. If a use needs
  more, an exact second moment stays possible. Chan, Golub and LeVeque's
  parallel algorithm would fold it.
- A pixel that more than K IDs reach loses the coverage of the smallest.
  What one film dropped cannot be restored when it is folded with another.
  So above K, the coverage of the dropped IDs depends on how the passes
  were split between films. Below K, the fold is exact. Cryptomatte's own
  renderers accept the same limit. A larger K costs memory and channels.

## Variance as written (#616)

- Only the color's variance is written, as two raw sources
  (docs/adr/0052-render-vars-are-named-as-hydra-names-them.md):
  `variance` and `relativeVariance`, three channels each, R, G and B. The
  color is what shows where an image is still noisy. Adaptive sampling
  measures the color too. A variance of another var waits for a use.
- What is written is the variance of the pixel's mean. It is the noise left
  in the image, and it falls toward 0 as samples accumulate. It is Bessel's
  `(E[x²] − E[x]²) · N / (N − 1)` over the pixel's count N
  (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md). For
  `relativeVariance`, it is that over `E[x]²`. The variance of single
  samples does not fall with N. So no threshold on it ever stops a pixel.
- Each sample is squared in the space the color is written in, ACEScg. A
  variance does not cross a change of color space channel by channel. So a
  film that accumulated squares of CIE XYZ could not give ACEScg's.
- The color's `E[x²]` is held only while a product has one of these vars.
  Later, it is also held while adaptive sampling is on, which reads the
  same planes.
- A pixel of fewer than 2 samples has no estimate and is written as 0. The
  commit warns of a product whose `samplesPerPixel` is below 2. Radiance is
  not negative. So a pixel whose mean is 0 had only samples of 0, and its
  relative variance is written as 0.

## Cryptomatte as written (#574)

- There are two raw sources
  (docs/adr/0052-render-vars-are-named-as-hydra-names-them.md):
  `cryptoObject` and `cryptoMaterial`. They are written as the Cryptomatte
  specification's layers `CryptoObject00…` and `CryptoMaterial00…`, with
  two ranks per RGBA layer. Compositors thus find them with no setup.
- An asset's matte is left out. Hydra does not carry a prim's `kind`. A
  compositor can pick an asset's objects by their paths in the manifest.
- An ID is the MurmurHash3_32 of a USD path. It is adjusted as the
  specification says, so that it never reads as a NaN, an infinity or a
  denormal float.
- The object's path is the one `GetScenePrimPath` gives. Each native
  instance has its own path. A point instancer's instances share their
  prototype's path. So the manifest stays as large as the stage's prims,
  and every name is a USD path.
- The material's path is that of the bound material. A prim on the
  fallback material has no material ID.
- A sample's ID is that of the surface its camera ray meets first. That
  surface is chosen after the presence program
  (docs/adr/0047-opacity-is-decided-in-traversal-by-a-presence-program.md).
  So stochastic opacity gives fractional coverage. A ray that meets nothing
  counts toward no ID.
- K is the RenderVar's `umbra:ranks` attribute, per var, and 6 when absent.
- The manifest holds each name with its ID. Every render node's sync builds
  it, since the sync knows the names it hashed. The render node sends it to
  the coordinator with the frame. The coordinator holds no stage, and
  writes the manifest in the OpenEXR header. Every render node builds the
  same one.
