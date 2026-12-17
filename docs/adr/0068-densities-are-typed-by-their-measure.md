# Densities are typed by their measure

This decision revises
docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md. ADR 0011
does not say which paths the path tracer builds. This decision says: the path
tracer builds them from the camera alone. This decision also settles what
docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md leaves to #102
about the spectral MIS's interface. It does not settle ADR 0050's
distribution of the hero.

Rule 3 was revised for the indirect light (#884). Densities still never
multiply along a path. But their ratios to the hero's, which have no unit, do
multiply. Rule 8's weight takes those ratios. "Spectral MIS along a path"
below says why.

The types are built (#753), in `umbra::sampling`. The chi-square test of the
integrator's tests takes them. The sampling of a light's point returns them
(#883), and so does the fallback material's BSDF (#884). MIS weighs the two at
each vertex of a path (#884). The pixel filter's and the lens's densities are
written in comments only.

A Monte Carlo estimator divides each sample's contribution by the density it
was drawn with. That density is per unit of some measure. The path tracer
draws three kinds of sample:

- directions by a BSDF, with a density per unit solid angle;
- points on a light, with a density per unit area;
- wavelengths, with a density per unit wavelength.

Multiple importance sampling compares the densities two strategies give the
same sample (Veach and Guibas, "Optimally Combining Sampling Techniques for
Monte Carlo Rendering", SIGGRAPH 1995). That comparison means nothing unless
the two are of one measure. A light's density per unit area becomes one per
unit solid angle only through the squared distance over the cosine at the
light. With each density a `float`, a forgotten factor still compiles. The
factor may be that conversion, a light's selection probability, a lobe of a
mixture, or the scale of a transform the density was measured through. The
image comes out biased, not broken, and no test of the build notices.

## The decision

1. **Three measures have a type each**:
   - `SolidAngleDensity<Space>`, per steradian;
   - `AreaDensity<Space>`, per square meter;
   - `WavelengthDensity`, per nanometer.

   Projected solid angle is not a measure of its own. It appears only inside
   a BSDF, as its |cos θ|.
2. **A density carries its space**, as points and vectors do
   (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md,
   docs/adr/0067-the-rest-of-imath-carries-its-space.md). A scale changes
   both areas and solid angles. A density moves from one space to another
   only by a named function that takes the transform. A wavelength has no
   space.
3. **The path tracer is unidirectional.** It builds paths from the camera,
   with next event estimation and MIS at each vertex. Densities never
   multiply along a path, and no type stands for their product. The only
   operation between a sample and its density is the division at the vertex
   that drew it, by the hero's density. The ratios of each wavelength's
   density to the hero's have no unit, and they do multiply along a path.
   They are `HeroRatios`, four numbers that a path carries. A path's light
   divides by their mean.
4. **Discrete choices are a `Probability`**, a number in [0, 1] without
   unit. A probability times a density is a density of the same measure and
   space. Densities of the same measure and space add, as the lobes of a
   mixture do. Other densities neither add nor compare. A sampler returns
   its density combined:
   - a light sampler returns the probability of the light times the density
     of the point on it;
   - a BSDF returns the density of its whole mixture of lobes.
5. **One function converts between measures.** `ToSolidAngle` takes an
   `AreaDensity<S>`, the shaded point, the point on the light and the
   light's normal, all in the same space S. It returns the
   `SolidAngleDensity<S>` p_A · ‖x − y‖² / |cos θ_x|. It converts this way
   only, which is all a unidirectional path tracer needs. Where the light is
   seen edge on, cos θ_x = 0. There the density is infinite and the sample's
   MIS weight is 0.
6. **A delta is not a density.** Three sources draw samples that no other
   strategy can draw. They are a distant light with an angle of 0, a light of
   radius 0, and a perfectly specular lobe. So a sample's density is either
   a density or a `Delta`. The two cases live in one type, and code handles
   them apart. A delta's MIS weight is 1, and its contribution is divided by
   nothing.
7. **Densities come in four wavelengths.** `SpectralDensity<D>` holds the
   densities the four wavelengths of a path give one sample. It holds them
   in four lanes, as throughputs are held. A sampler always returns the
   four. It repeats one value when the density does not depend on
   wavelength. A delta is one in all four lanes or in none. A dispersive
   event is not a delta per lane: it cuts the path to its hero.
8. **The MIS weight takes two `SpectralDensity` of one measure and
   space.** One is the strategy that drew the sample, and the other is the
   other strategy. The weight also takes the `HeroRatios` of the path before
   the sample. It returns a `SpectralWeight`, a weight without unit per
   wavelength, which multiplies the throughput. Deltas never reach it. Its
   heuristic is inside it: the balance heuristic over the eight densities,
   each counted by its wavelength's ratio. That is ADR 0050's heuristic for
   the wavelengths. Changing the heuristic to the power heuristic between
   strategies changes no type. A density of another measure does not compile
   as its argument.
9. **`umbra::sampling` owns them**: the density types, `Probability`,
   `Delta`, `SpectralDensity`, `SpectralWeight`, `ToSolidAngle` and the MIS
   weight. They sit beside the sampler, which already owns the concept of a
   density. They are single-source
   (docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md).
   They cost nothing at run time, since each is laid out as the floats it
   holds. The camera, the lights, the materials and the integrator depend on
   them.

## Spectral MIS along a path

This section was added with the indirect light (#884). ADR 0050 keeps one
hero for a whole path, and rule 3 weighed each vertex alone. Together they
biased the estimate. Take a path of vertices X₁ … Xₙ, over the four
wavelengths that may lead it. Its density is a mean of products:

  p(X₁ … Xₙ) = (1/4) Σₖ Πᵥ p(Xᵥ | λₖ)

Dividing each vertex by its own mean, Πᵥ (1/4) Σₖ p(Xᵥ | λₖ), is the product
of the means. It differs as soon as two vertices have densities that depend
on the wavelength. Two vertices of densities (2, 1, 2, 1) give a path of
density 2.5. The product of the means is 2.25, and the path comes out 11% too
bright.

The fix keeps rule 3's spirit. Densities still never multiply. Each
wavelength k carries the ratio rₖ = Πᵥ p(Xᵥ | λₖ) / p(Xᵥ | λ₀), a number
without unit. Then p(X₁ … Xₙ) = Πᵥ p(Xᵥ | λ₀) · (1/4) Σₖ rₖ. The throughput
divides by the hero's density at each vertex, once. The light divides by the
mean of the ratios. At a vertex, MIS compares the densities of the two
strategies, mixed by the ratios: (1/4) Σₖ rₖ p(x | λₖ). These mixed densities
keep the measure and space of the vertex.

Considered with it:

- **A product of densities, typed.** It would have to carry the measure of
  every vertex. It invites what rule 3 forbids.
- **Densities that never depend on the wavelength.** It holds for the
  fallback material, but not for a layered or a colored metal BSDF. The bias
  would come back with the first material network.
- **Cutting the path to its hero at the first such vertex**, as a dispersive
  event does. It throws away three wavelengths, and the color noise they
  remove.

## Considered options

- **A `float` per density, as pbrt has it.** It is the simplest, and every
  mistake this decision is about compiles.
- **Projected solid angle as a fourth measure.** It makes a cosine-weighted
  BSDF's density tidier. But every strategy must then convert before MIS
  compares it with a light's.
- **Densities without a space, all in `World`.** Take a light sampled in its
  own space, through a scaled transform. It would give a density per square
  meter of that space, and nothing would ask for the Jacobian.
- **A bidirectional path tracer.** It renders caustics, and light that only
  enters indirectly, better. But it has three costs:
  - its MIS weights need the product of every vertex's density in area
    measure;
  - it stores each light path for the camera's paths to join, which a
    wavefront of fixed queue slots does not hold well;
  - a real lens, presence and light linking would all be needed from both
    ends.

  Path guiding or manifold next event estimation may be added to a
  unidirectional path tracer later. They keep this model of densities.
- **A flag beside the density for a delta.** It is pbrt's, and nothing makes
  the code read it. A `bool` member is also against umbra's rules.
- **The types in `umbra::math`, or in `umbra::integrator`.** `math` is the
  layer over Imath and geometry, and a density is a concept of sampling. In
  `integrator`, the camera, the lights and the materials, which sample too,
  would depend on the integrator.

## Consequences

- The path tracer (#102) is written with these types from its first line. A
  missed conversion, selection probability, mixture or Jacobian fails to
  compile.
- The chi-square harness of the integrator's tests (#725) takes a typed
  density, per unit area of the chart it tests a routine on.
- How the hero is distributed over the visible range stays #102's to settle.
  So does the `WavelengthDensity` the hero is drawn with.
- Caustics through specular paths stay noisy until a later technique adds to
  the unidirectional path tracer.
