# Gaussian splats are captured light

It is decided and not built. umbra renders no Gaussian splat field.

A Gaussian splat field (`UsdVolParticleField3DGaussianSplat`, #602)
reconstructs a real place from photographs. It holds millions of small
elliptical Gaussians. Each Gaussian has an opacity, and a color that varies
with the direction it is seen from, as spherical harmonics. A shot uses a
field as a captured environment with CG inside it.

A splat's color is not a material. It is the light a camera saw at the
place when it was captured. The light, shadows and reflections of that day
are already in it. Lighting it again with the stage's lights would add the
light twice. A wall captured in the sun, lit again by the stage's sun,
would hold twice its light. Nothing in a splat separates its light from its
surface. So there is no physical way to relight it, and umbra renders as
physically as it can.

## The decision

- **A splat field emits its captured light.** The field is an emitting and
  absorbing medium. Each Gaussian absorbs by its opacity. Each Gaussian
  emits its color in the direction a ray sees it from. A ray through the
  field gathers the emission of the Gaussians it crosses. The Gaussians in
  front of each one attenuate its emission. The camera sees the place as
  it was captured.
- **It receives no light from the stage.** No light of the stage, and no
  light the CG reflects, changes what a splat emits.
- **It occludes and is seen.** The field's opacity attenuates a shadow ray
  through it. So the field casts shadows on the CG. The CG's reflections
  and refractions see the field as the camera does.
- **Its colors are illuminants.** At the sync, a splat's color is converted
  from its color space to ACEScg. It is uplifted with the illuminant kind
  (docs/adr/0007-spectral-rendering-from-acescg.md), as an emission's is.

## Consequences

- The CG does not shadow or light the captured place. A CG object's shadow
  on a captured floor needs a proxy of the floor and the compositing of
  #577 to #579. A shot filmed on a plate needs the same.
- A field's light lights the CG, as an emitting medium does. The
  integrator samples it as any emitter it finds by its paths.
- A field is many overlapping semi-transparent primitives along a ray.
  #602 settles the rest:
  - how they are traversed and composited in depth order, in the any-hit
    stage
    (docs/adr/0047-opacity-is-decided-in-traversal-by-a-presence-program.md)
    or as a volume;
  - the color space the stage's splats are in.
- An image with a splat field is physically correct for the CG. It is
  faithful to the capture for the field. It is not a relit capture.
