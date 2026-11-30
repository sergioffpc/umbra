# examples

Example USD scenes to render with `umbra render`. Each renders through the
RenderSettings prim its stage names and writes its products into the
directory it is rendered from.

- `cornell_box.usda`: the Cornell box, from the measurements of the Cornell
  University Program of Computer Graphics, in millimetres. A rect light on
  the ceiling lights a white box with a red wall on the left and a green
  wall on the right, and two white blocks. Its meshes are the measured
  polygons, rendered as authored, not subdivided. It renders a 512×512
  product, `cornell_box.exr`, at 256 samples per pixel, with the color,
  albedo, normal, depth and denoised color.

To render it on every device, from a directory of your own:

```sh
umbra render <repository>/examples/cornell_box.usda
```

`--devices=cpu0` or `--devices=gpu0` picks the devices, and
`--display=tev` shows the frame in tev as it renders.

## More scenes

Production and test scenes published in USD, each under its own license,
which their pages give; none is copied here. They go well beyond the Cornell
box, so a stage may hold prims of types umbra does not render: it skips
them, and `--stats` counts them under `sync.prim_types.unsupported`.

- [Kitchen Set](https://openusd.org/release/dl_downloads.html), from Pixar:
  a kitchen of many assets composed through references, small to
  download, and the scene most USD tools are first tried on. The same page links Pixar's other sample assets.
- [ALab](https://dpel.aswf.io/alab/), from Netflix Animation Studios
  (formerly Animal Logic), in the Academy Software Foundation's Digital
  Production Example Library: a full production scene of over 300 assets,
  with textures, cameras and lights, in parts that download apart.
- [4004 Moore Lane](https://dpel.aswf.io/4004-moore-lane/), from Intel, in
  the same library: a house whose geometry is built to bring out typical
  problems, and whose layers are built for testing.
- [Moana Island Scene](https://www.disneyanimation.com/resources/moana-island-scene/),
  from Walt Disney Animation Studios: an island from the film, of billions
  of instanced primitives, with a USD version of 15 GB, to measure a render
  at production scale.
- [USD Working Group assets](https://github.com/usd-wg/assets): small
  assets for teaching and for testing, each meant as a unit test of one
  feature of USD, with its documentation and its license in its readme.
- [Apple's AR Quick Look gallery](https://developer.apple.com/augmented-reality/quick-look/):
  single objects as USDZ, a USD stage and its textures in one file, which
  `umbra render` opens as it opens a `.usda`.

[Poly Haven](https://polyhaven.com/) has HDR environment maps, CC0, for the
texture of a dome light, and PBR textures and models to build a scene of
your own from.

## Learning USD

- [OpenUSD documentation](https://openusd.org/release/index.html), from
  Pixar: the specification of the format, its schemas and its API, and
  [tutorials](https://openusd.org/release/tut_usd_tutorials.html) that
  build a stage step by step.
- [USD Survival Guide](https://lucascheller.github.io/VFX-UsdSurvivalGuide/),
  by Luca Scheller: how composition, layers and the stage work, with the
  Python to try each.
- [Learn OpenUSD](https://www.nvidia.com/en-us/learn/learning-path/openusd/),
  from NVIDIA: a free course from the stage's basics to composition.
- [USD Cookbook](https://github.com/ColinKennedy/USD-Cookbook), by Colin
  Kennedy: small, runnable examples of one feature each.
