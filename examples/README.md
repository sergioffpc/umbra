# examples

Example USD scenes to render with `umbra render`. Each scene renders
through the RenderSettings prim that its stage names. It writes its products
into its run directory, under `output/` in the directory you render it
from. See
[Where a render writes](../apps/umbra/README.md#where-a-render-writes).

- `cornell_box.usda`: the Cornell box, from the measurements of the Cornell
  University Program of Computer Graphics, in millimeters.
  - A rect light on the ceiling lights the box.
  - The box has a red wall on the left and a green wall on the right. Its
    back wall is white, its floor beige and its ceiling light gray.
  - Two blocks stand in the box: a short yellow one and a tall blue one.
  - The measured box is white but for its two side walls. Here, each white
    surface has a color of its own, so that the albedo tells them apart.
  - The light has 60 nits. That makes the walls about 1 nit bright, which a
    viewer shows best.
  - The meshes are the measured polygons. They render as authored, not
    subdivided.
  - The scene renders a 512×512 product,
    `output/cornell_box/final/default/cornell_box.exr`, at 256 samples per
    pixel. The product holds the color, albedo, normal, depth and denoised
    color.

- `cornell_box_movie.usda`: the Cornell box as a movie of 48 frames, two
  seconds at 24 frames per second.
  - The camera moves 100 mm towards the box over the frames.
  - Each frame is a 256×256 product, `cornell_box.<frame>.exr`, at 64
    samples per pixel, so that the frames render quickly.
  - `umbra encode` joins the frames of its runs into `cornell_box.mp4`.

- `showcase.usda`: the scene of the README's image, which shows what the
  latest release renders. Each release changes it to show what it adds.
  Here, it is the Cornell box, with its product named `showcase.exr`.
  `python3 -m forge release --showcase` renders it into
  `docs/images/showcase.png`.

To render the Cornell box on every device, from a directory of your own:

```sh
umbra render <repository>/examples/cornell_box.usda
```

`--devices=cpu0` picks the devices. `--display=tev` shows the frame in tev
as it renders. `--display=tev://<host>[:<port>]` shows it in a tev on
another machine.

To render the movie in two runs, as two tasks of a render farm would, and
encode it:

```sh
umbra render <repository>/examples/cornell_box_movie.usda --frames=1..24
umbra render <repository>/examples/cornell_box_movie.usda --frames=25..48
umbra encode <repository>/examples/cornell_box_movie.usda
```

The frames go into `output/cornell_box_movie/final/1-24/` and `25-48/`, and
the movie beside them, in `output/cornell_box_movie/final/cornell_box.mp4`.
See [Making a movie](../apps/umbra/README.md#making-a-movie).

## More scenes

These production and test scenes are published in USD. Each is under its
own license, which its page gives. The repository copies none of them.

These scenes go well beyond the Cornell box. A stage may hold prims of types
that umbra does not render. Umbra skips them. The stats report counts them
under `render_nodes[].sync.prim_types.unsupported`.

- [Walt Disney Animation Studios data sets](https://www.disneyanimation.com/data-sets/):
  production data from the studio's films. Among them is the Moana Island
  Scene, an island of billions of instanced primitives. It measures a render
  at production scale.
- [ALab](https://dpel.aswf.io/alab/), from Netflix Animation Studios: a full
  production scene of over 300 assets, with textures, cameras and lights. It
  is part of the Academy Software Foundation's Digital Production Example
  Library.
- [Intel's graphics research samples](https://www.intel.com/content/www/us/en/developer/topic-technology/graphics-research/samples.html):
  scenes that Intel publishes for rendering research.

For materials, [Physically Based](https://physicallybased.info/) gives the
measured values of real materials. Among them are base color, index of
refraction and roughness. You can set them on a material of your own.

## Learning USD

- [OpenUSD documentation](https://openusd.org/release/index.html), from
  Pixar: the specification of the format, its schemas and its API.
