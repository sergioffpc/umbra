# Gaussian splats are captured light

It is decided and not built: umbra renders no Gaussian splat field.

A Gaussian splat field (`UsdVolParticleField3DGaussianSplat`, #602)
reconstructs a real place from photographs: millions of small elliptical
Gaussians, each with an opacity and a color that varies with the direction
it is seen from, as spherical harmonics. Its use in a shot is a captured
environment with CG inside it.

A splat's color is not a material. It is the light a camera saw at the
place when it was captured, with the light, shadows and reflections of that
day already in it. Lighting it again with the stage's lights would add the
light twice: a wall captured in the sun, lit again by the stage's sun,
would hold twice its light. Nothing in a splat separates its light from
its surface, so there is no physical way to relight it, and umbra renders
as physically as it can.

## The decision

- **A splat field emits its captured light.** It is an emitting and
  absorbing medium: each Gaussian absorbs by its opacity and emits its
  color in the direction a ray sees it from. A ray through the field
  gathers the emission of the Gaussians it crosses, each attenuated by
  those in front of it. The camera sees the place as it was captured.
- **It receives no light from the stage.** No light of the stage, and no
  light the CG reflects, changes what a splat emits.
- **It occludes and is seen.** A shadow ray through the field is
  attenuated by its opacity, so the field casts shadows on the CG, and the
  CG's reflections and refractions see the field as the camera does.
- **Its colors are illuminants.** A splat's color is converted from its
  color space to ACEScg at the sync and uplifted with the illuminant kind
  (docs/adr/0007-spectral-rendering-from-acescg.md), as an emission's is.

## Consequences

- The CG does not shadow or light the captured place: a CG object's
  shadow on a captured floor needs a proxy of the floor and the
  compositing of #577 to #579, as a shot filmed on a plate does.
- A field's light lights the CG, as an emitting medium does, and is
  sampled as any emitter the integrator finds by its paths.
- A field is many overlapping semi-transparent primitives along a ray;
  how they are traversed and composited in depth order, in the any-hit
  stage (docs/adr/0047-opacity-is-decided-in-traversal-by-a-presence-program.md)
  or as a volume, and the color space the stage's splats are in, are
  #602's to settle.
- An image with a splat field is physically correct for the CG and
  faithful to the capture for the field; it is not a relit capture.
