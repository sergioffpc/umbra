# examples

Example USD scenes to render with `umbra render`. Each renders through the
RenderSettings prim its stage names and writes its products into its run
directory, under `renders/` in the directory it is rendered from (see
[Where a render writes](../apps/umbra/README.md#where-a-render-writes)).

- `cornell_box.usda`: the Cornell box, from the measurements of the Cornell
  University Program of Computer Graphics, in millimeters. A rect light on
  the ceiling lights a box with a red wall on the left, a green wall on the
  right, a white back wall, a beige floor and a light gray ceiling, and two
  blocks, the short one yellow and the tall one blue. The measured box is
  white but for its two side walls: each of its white surfaces has a color
  of its own here, so that the albedo tells them apart. The light has 60 nits,
  which makes the walls about 1 nit bright, as a viewer shows best. Its meshes are the measured polygons, rendered as
  authored, not subdivided. It renders a 512×512
  product, `renders/cornell_box/final/default/cornell_box.exr`, at 256
  samples per pixel, with the color, albedo, normal, depth and denoised
  color.

To render it on every device, from a directory of your own:

```sh
umbra render <repository>/examples/cornell_box.usda
```

`--devices=cpu0` picks the devices, and
`--display=tev` shows the frame in tev as it renders, or
`--display=tev://<host>[:<port>]` in a tev elsewhere.

## More scenes

Production and test scenes published in USD, each under its own license,
which their pages give; none is copied here. They go well beyond the Cornell
box, so a stage may hold prims of types umbra does not render: it skips
them, and the stats report counts them under
`render_nodes[].sync.prim_types.unsupported`.

- [Walt Disney Animation Studios data sets](https://www.disneyanimation.com/data-sets/):
  production data from the studio's films, among them the Moana Island
  Scene, an island of billions of instanced primitives, to measure a render
  at production scale.
- [ALab](https://dpel.aswf.io/alab/), from Netflix Animation Studios, in
  the Academy Software Foundation's Digital Production Example Library: a
  full production scene of over 300 assets, with textures, cameras and
  lights.
- [Intel's graphics research samples](https://www.intel.com/content/www/us/en/developer/topic-technology/graphics-research/samples.html):
  scenes that Intel publishes for rendering research.

For materials, [Physically Based](https://physicallybased.info/) gives the
measured values of real materials (base color, index of refraction,
roughness, and more) to set on a material of your own.

## Learning USD

- [OpenUSD documentation](https://openusd.org/release/index.html), from
  Pixar: the specification of the format, its schemas and its API.
