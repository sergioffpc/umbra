# Question 1: is the image right?

The four properties of this question decide whether a render shows what the
stage describes. A mistake here seldom crashes: the program ends well, and
the image is wrong.

- [Physical correctness](#physical-correctness)
- [Numerical robustness](#numerical-robustness)
- [Determinism](#determinism)
- [Sampling efficiency](#sampling-efficiency)

## Physical correctness

**Question.** Does the code compute the light that its theory says it
computes?

**Applies to.** `render/backend/*`, `device/cpu`, `device/gpu`,
`base/colorimetry`, `base/math`, `contract/film`, `contract/prim`,
`coordinator/image`, and the modules of `render/frontend/` that convert a
stage's values: `delegate`, `ies` and `subdivision`.

**umbra's standard.**

- The first quality goal of `docs/architecture.md` (*Quality goals*):
  physical realism by default.
- ADRs 0007, 0011, 0041, 0045, 0050, 0068 and 0087.
- The method that the code cites. Each file names the published method that
  it implements, and `docs/references.md` lists the sources.
- `GLOSSARY.md`, for what each quantity is and which file owns it.

**Tools already check.**

- A point, a vector or a transform used in the wrong coordinate space does
  not compile (ADRs 0063 and 0067).
- A value with the wrong unit does not compile (ADR 0069).
- A density in the wrong measure does not compile: a density per solid angle
  never stands where one per area belongs (ADR 0068).

**Take stock of.** Every estimator and every sampling routine of the target: what it
samples, its density, the measure of that density, and the test that checks
it.

**Look for.**

- An estimator that divides by a density other than the one that drew the
  sample.
- A weight that mixes two sampling strategies from densities that are not
  those of the two strategies, or not in the same measure.
- A raw number at a boundary that steps around the typed densities, with a
  cosine or a change of measure left out.
- A material that returns more light than it receives, or one that gives
  another value when the two directions swap.
- A path ended at random whose survivors are not divided by their chance to
  survive.
- A bias added on purpose, such as a clamp or an artistic control, that no
  comment and no ADR records.
- Code that treats the hero wavelength and forgets the other three.
- Code that differs from the formula of the method it cites, and does not
  say so.
- A conversion at the Hydra boundary that loses a unit, a color space or an
  axis.

**Proof.**

- The physical property tests, whose support is in
  `tests/render/backend/integrator/`: `chi_square.h` shows that samples
  follow their density and that the density integrates to 1;
  `white_furnace.h` shows that a white furnace renders the environment's
  light at every pixel, so that nothing gains or loses light;
  `reciprocity.h` shows that a material is the same in both directions.
- The reference image tests of `tests/references/`.
- `python3 -m forge check --filter <regex>` runs the tests whose name
  matches.
- A sampling routine or a material with no such test is itself a finding:
  **Testing policy** of `CONTRIBUTING.md` asks that a rendering algorithm be
  checked by the physical property that shows it right.

## Numerical robustness

**Question.** Does every number stay finite and meaningful, for every input
that a stage can give?

**Applies to.** `render/backend/*`, `device/*`, `base/math`, `base/quantity`,
`base/colorimetry`, `contract/film`, and `render/frontend/delegate` and
`subdivision`, which receive a stage's geometry.

**umbra's standard.**

- **Floating point**, **Invariants**, **Contracts** and **Integers,
  conversions and booleans** in `CONTRIBUTING.md`.
- ADR 0059: an invariant that no type expresses is asserted.
- *Safety* in `docs/architecture.md`: the rendering modules state their
  contracts with `UMBRA_EXPECTS` and `UMBRA_ENSURES`. A uniform number lies
  within [0, 1], a direction has the length 1, a density is above 0, a value
  is finite.
- *Level 2: inside a device* in `docs/architecture.md`: the gather drops a
  sample with a NaN or a faulty infinity whole, and counts it.
- `GLOSSARY.md`: **Firefly** and **Self-intersection**.

**Tools already check.**

- A conversion that can lose a value is explicit.
- A fast-math region follows a `// SAFETY:` comment (`checks/safety_comment.py`).
- The `asan` preset runs the tests under UBSan.
- A Debug build checks the contracts as the tests run.

**Take stock of.** Every division, square root, inverse trigonometric function and
normalization on a value that an input reaches: the operand, the range it
can take, and what guards it.

**Look for.**

- A division whose divisor is 0 for a legal input: a triangle of no area, a
  density of 0, a grazing angle, a vector of no length, a roughness of 0, an
  empty list of lights.
- A square root or an arc cosine of a value that rounding pushes out of its
  domain.
- A difference of two nearly equal numbers, whose result is mostly rounding.
- A test for equality between two computed floats.
- A sum over a great many samples that loses its small terms.
- An offset against self-intersection of a fixed size, which fails far from
  the origin or on a very large or very small scene.
- An index or a count that overflows at a large resolution, a high sample
  count or a great many prims.
- A function that assumes a range and states no contract for it.
- A test for NaN inside a fast-math region: the compiler may remove it, since
  fast-math tells it that no NaN exists.
- A cause of NaN that the dropped samples hide. The count of dropped samples
  is a symptom. The finding is the line that makes the NaN.

**Proof.**

- `python3 -m forge check --preset asan --filter <regex>`, for undefined
  behavior.
- A Debug run of the module's tests, for a broken contract.
- A property test over the whole domain of an input: a `FUZZ_TEST`, as
  **Testing policy** describes.
- The count of dropped samples in a run's report (`apps/umbra/diagnostics.md`).
- A stage with the degenerate input, described in the report when no test
  holds one.

## Determinism

**Question.** Does a frame's image depend on the stage, the frame and the
frame's number in the run, and on nothing else?

**Applies to.** `render/backend/sampler`, `integrator`, `guiding` and
`light`, `device/*`, `render/frontend/session`, `commit` and `subdivision`,
`network/service`, `coordinator/run` and `coordinator/checkpoint`.

**umbra's standard.**

- *Determinism* in `docs/architecture.md`. Two renders of a frame agree up to
  the rounding of floats, never bit for bit, since samples may join a mean in
  another order. That is decided: a difference within rounding is no finding.
- The sampler is seeded by the pixel, the pass and the frame's number alone.
- What a session rendered before does not change a frame.
- ADRs 0026, 0036, 0094 and 0095.

**Tools already check.** Nothing at compile time. The tests below check some
cases.

**Take stock of.** Every source of chance or of order: each random draw and its seed,
each container walked, each id compared, each sum that several threads make.

**Look for.**

- A random draw seeded by anything else: the time, a thread, a device's
  index, an address, a counter that several threads share.
- A result that depends on the order in which a container without an order is
  walked, or on the value or the order of an id.
- A table that a sample picks from, such as the table of the lights, whose
  order follows ids that the session's history decides.
- A result that depends on how the work is cut: the number of devices, of
  threads, of render nodes, the size or the order of the zones and image
  tiles.
- A choice, such as a branch or a pick, made from a sum whose order varies.
  The sum may differ by rounding. The choice must not.
- A value carried from one frame to the next.
- A read of memory that nothing has set.
- A resumed run that draws other samples than the same run without a stop.
- A name or an order that OpenUSD's threads decide.

**Proof.**

- `tests/render/frontend/session/session_test.cc`: a render node that joins
  at a later frame renders it as one that rendered the earlier frames.
- `tests/render/backend/integrator/device_agreement.h`: the CPU and the GPU
  render the same films.
- Two renders of one frame, with other counts of devices or threads, compared
  within the tolerances of `tests/references/reference_image.h`.

## Sampling efficiency

**Question.** For the same time, how much noise is left in the image?

A better choice of samples often gains more than faster code: an image with
half the noise needs a quarter of the samples.

**Applies to.** `render/backend/sampler`, `light`, `material`, `guiding`,
`integrator`, `density`, `spectrum` and `camera`, and the adaptive sampling
of `device/*`.

**umbra's standard.**

- ADRs 0050, 0068, 0095 and 0097.
- ADRs 0043 and 0058: a film holds the means of the squares, from which the
  noise of a pixel follows.
- The method that the code cites, and what its paper claims of its noise.

**Tools already check.** The chi-square test shows that samples follow their
density. It does not show that the density is a good one.

**Take stock of.** Every sampling strategy: what it draws, its density, and the
strategy it is mixed with, if any.

**Look for.**

- A density far from the shape of what it samples: uniform directions where
  the cosine or the material's lobe is known; a light picked with no regard
  for its power or its distance.
- A strategy that works alone where a second one covers its weak case, with
  no weight to mix them.
- A weight that grows very large: a tiny density where the value is not
  tiny. Each such sample is a firefly.
- A random end of paths that kills paths that carry much light, or keeps
  paths that carry none.
- A dimension of the sampler used twice, or two bounces that share one, so
  that their samples line up.
- A ray traced whose result is known to be 0 before it starts: below the
  surface, toward a light that faces away, with nothing left to carry.

**Proof.**

- The noise at equal time, on a fixed stage, before and after a change. The
  benchmarks of `bench/` time the code and do not measure noise, so the
  report names the stage, the time and the figure to compare.
- Reading alone leaves such a finding *suspected*. A citation of a published
  comparison raises its weight, and does not make it *measured*.
