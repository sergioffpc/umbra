# Lights are physical: no artistic light controls

This decision is superseded by docs/adr/0087-lights-take-artistic-controls.md:
lights take the artistic controls of UsdLux.

docs/adr/0009-lights-light-everything.md left out light and shadow linking.
umbra honors them since
docs/adr/0041-lights-link-and-prims-choose-their-rays.md. The controls this
decision leaves out stay out.

UsdLux gives its lights controls with no physical counterpart, besides
light and shadow linking (docs/adr/0009-lights-light-everything.md):

- `diffuse` and `specular`, which scale what a light gives the diffuse
  and the specular lobes of a surface apart;
- `shaping:focus` and `shaping:focusTint`, which concentrate the emission
  of an area light along its normal and tint what falls outside it;
- `shaping:cone:softness`, which fades the emission towards the edge of
  the cone;
- `shaping:ies:angleScale`, which remaps the angles of an IES profile into
  a distribution that no fixture emits, without conserving its power. A
  narrower beam is another optic, measured in another IES file;
- `ShadowAPI`'s `shadow:enable`, `shadow:color`, `shadow:distance`,
  `shadow:falloff` and `shadow:falloffGamma`, which turn off, tint or fade
  a light's shadows.

No physical emitter lights the diffuse part of a surface more than its
specular part. No shadow is colored or ends at a distance. umbra aims to
render as physically as it can, so it does not honor these controls. The
Scene's lights hold none of them.

What UsdLux gives the lights that is physical stays:

- the shape and size of the emitter;
- its intensity, exposure and power normalization;
- its color;
- its color temperature, as a blackbody
  (docs/adr/0007-spectral-rendering-from-acescg.md);
- the angle of its cone, a barn door that blocks emission outside it.

A stage that authors these controls is still rendered, and the difference is
not silent. At the end of `Syncing scene`, one warning for each control
reports the lights that author it. The warning gives their count and the
first of them.

## Consequences

- The integrator evaluates every light with the same BSDF, and traces its
  shadows as any other ray. A light needs no per-lobe weight and no shadow
  state.
- A stage lit for another renderer with these controls renders differently
  in umbra:
  - a light lights the lobe it was kept from;
  - a focused light spreads as UsdLux's unfocused emission;
  - a soft cone ends sharply;
  - an IES profile keeps the beam it was measured with;
  - shadows fall where the artist removed or tinted them.
