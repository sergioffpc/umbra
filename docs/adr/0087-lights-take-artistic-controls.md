# Lights take the artistic controls of UsdLux

This decision supersedes docs/adr/0010-lights-are-physical.md. It revises
docs/adr/0041-lights-link-and-prims-choose-their-rays.md in two ways. ADR 0041
kept the controls of ADR 0010 out, and this decision takes them in. It also says
how a path finds a light that links its shadows, which ADR 0041 left open.

It is decided and not built. umbra still ignores these controls, with a
warning for each.

## Why

ADR 0010 left out every control that no real lamp has. It put physical realism
above what an artist asks for. But a light in a film is placed to tell a story,
and not to copy a lamp. An artist removes the highlight of a light from an eye,
or lifts a shadow that hides a face. Without the controls, the artist does it
later, in compositing, with less to work on.

The controls also come with the scenes. A stage lit for another renderer
authors them, and it renders differently in umbra.

ADR 0041 already left physical realism once, for linking and visibility. This
decision goes on from there: **light is physical by default, and does what the
artist asks when the stage asks for it.** A stage that authors none of the
controls renders as before.

## The decision

umbra honors the controls below as UsdLux defines them, on lights and on mesh
lights. Each has a neutral value, which changes nothing.

### The shape of the emission

These multiply the light that leaves in a direction. θ is the angle between
that direction and the axis of the light.

- **`shaping:focus` and `shaping:focusTint`.** The factor is f = |cos θ|^focus.
  The color is multiplied by f · white + (1 − f) · focusTint. A focus of 0 or
  less changes nothing.
- **`shaping:cone:softness`.** The light fades from full to none between the
  angle (1 − softness) · cone and the cone's edge, by a smoothstep.
- **`shaping:ies:angleScale`.** It remaps the vertical angle before the IES
  profile is read. It waits for the profiles themselves (#94).

A light has one function that gives its emission in a direction. A light that
is sampled and a light that a ray meets both call it. So the weights of
multiple importance sampling (MIS) stay as they are. The power by which a light
is chosen follows the shaped emission. It is never 0 for a light that shines
somewhere.

Distant lights and domes ignore these controls, as they ignore the cone.

### What a surface does with the light

- **`diffuse` and `specular`.** They scale what the light gives the diffuse and
  the specular lobes of the surface that it reaches directly. The light that
  this surface sends on to others carries the scaled value, and is not scaled
  again.

The scale belongs to the light and the lobe, and not to how the path found the
light. So a light that is sampled and a light that a bounce meets are scaled
alike. `specular` has an effect only on a surface that has a specular lobe.
Every surface is matte today.

### The shadows

A shadow control changes how much of the light passes something in its way:

- **`shadow:enable`** off: everything passes.
- **`shadow:color`**: the light in shadow is multiplied by this color, in place
  of black.
- **`shadow:distance`**: only what lies within this distance of the surface
  casts a shadow. A negative distance is no limit.
- **`shadow:falloff` and `shadow:falloffGamma`**: the shadow weakens over the
  last `falloff` meters of the distance, by the power `falloffGamma`. The
  distance that counts is that of the nearest thing in the way.

These break an assumption of MIS. A path finds a light in two ways: it draws a
point on the light, or its bounce meets the light. MIS weighs the two as two
estimates of the same light. But a bounce stops at the thing in the way. It
never brings the light that a shadow control lets through:

```
                    light
                   ╱     ╲
   a point drawn  ╱       ╲  a bounce
   on the light  ╱         ▓  stops here, though the control
                ╱           ╲ lets the light pass
           ────●─────────────●────
```

So a light that authors a shadow control is found in one way only:

- A surface whose BSDF has a density gets the light from the point drawn on the
  light, with the whole weight. A bounce from it that meets the light adds
  nothing.
- A perfect mirror cannot draw points on a light. Its reflection shows the light
  as the camera sees it, and the shadow controls have no effect on it.

A light with neutral shadow controls keeps both ways, and pays nothing.

### Light and shadow linking

The two collections of ADR 0041 meet the same question:

- **`shadowLink`** lets a light pass the prims outside the collection. A bounce
  stops at such a prim, as it stops at what a shadow control lets the light
  pass. So a light whose `shadowLink` is not the default is found in one way
  only, by the rule above.
- **`lightLink`** needs no such rule. A surface that the light does not
  illuminate gets nothing from it, whether the path draws a point on the light
  or a bounce meets it. Both ways leave out the same light, so MIS holds.

## What stays out

- **Light filters.** UsdLux says that a light has filters, and not what any of
  them does. Each renderer has its own. Their warning stays.
- **Changing light by a light path expression**, such as twice the light of the
  paths that reflect once. The render vars of
  docs/adr/0046-light-path-expressions-run-as-umbras-own-tables.md (#97) come
  first, and a decision of its own follows.

## Considered options

- **Keep ADR 0010.** The image of a stage stays physically correct, whatever
  the stage asks. The stage still looks wrong to the person who lit it.
- **An option that turns the controls off.** The stage already says what it
  wants. An override layer sets the controls to their neutral values.
- **Shadow controls with both ways of finding a light.** The light behind an
  object would be weighed for a bounce that never brings it, so shadows would
  come out too dark.

## Consequences

- An image of a stage that authors these controls is no longer physically
  correct. It is what the artist asked for.
- The render data of a light holds the controls, and the host and the devices
  copy them.
- A light with a shadow control or a `shadowLink` has more noise on glossy surfaces, where a
  bounce would have found it more easily.
- `falloff` needs the nearest thing in the way, and not just any. Its shadow
  rays cost as much as other rays.
- A control's warning goes in the change that honors it.
