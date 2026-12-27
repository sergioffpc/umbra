# examples

Scenes to try umbra with. [umbra's manual](../apps/umbra/README.md) explains
the words used here.

| Scene | What it renders |
| --- | --- |
| [`cornell_box.usda`](#the-cornell-box) | one image of a small room with a lamp |
| [`cornell_box_movie.usda`](#the-cornell-box-as-a-movie) | the same room in 48 images, which make a movie |
| [`showcase.usda`](#the-showcase) | the image of the repository's README |

Each scene says in its render settings which images to make. umbra writes them
under `output/`, in the directory you run it from (see
[Where a render writes](../apps/umbra/README.md#where-a-render-writes)). In the
commands, `<repository>` is the directory that holds this repository.

## The Cornell box

The Cornell box is a real box, which the Cornell University Program of Computer
Graphics built and measured. Its simple shapes and known sizes let people
compare a computed image with a photograph of the box. Many renderers use it as
their first scene:

```sh
umbra render <repository>/examples/cornell_box.usda
```

The image shows:

- a lamp on the ceiling, which is a rect light, a rectangle that glows;
- a red wall on the left and a green wall on the right;
- a white wall at the back, a beige floor and a light gray ceiling;
- two blocks on the floor, a short yellow one and a tall blue one.

Look at the parts that the lamp does not reach. The ceiling is lit by the floor
and the walls. The red and the green walls tint what stands near them. This is
the light that goes from surface to surface.

The scene has the sizes of the measured box, in millimeters. Two things differ
from it:

- **The colors.** In the measured box, all is white but the two side walls.
  Here, the floor, the ceiling and the blocks each have a color of their own.
  So the albedo, the image of the surfaces' own colors, tells them apart.
- **The brightness of the lamp**, 60 nits (cd/m²). It makes the walls about
  1 nit bright. A viewer shows that well without any adjustment.

The image has 512 by 512 pixels, with 256 samples in each. It is the file
`output/cornell_box/final/default/cornell_box.exr`, which holds the color, the
albedo, the normal, the depth and the denoised color.

Two options to try with it:

- `--devices=all,gpu` renders on the machine's GPUs, and not on its processors.
  `umbra devices` lists the devices, and `--devices=cpu0` renders on one alone;
- `--display=tev` shows the image in the viewer tev as it renders, and
  `--display=tev://<host>` in a tev on another machine (see
  [Watching a render](../apps/umbra/README.md#watching-a-render)).

## The Cornell box as a movie

`cornell_box_movie.usda` is the same box in 48 frames, two seconds at 24 frames
per second. The camera moves 100 mm toward the box meanwhile. Each frame is an
image of 256 by 256 pixels with 64 samples in each, so that the frames render
quickly.

The machines of a render farm each render a part of the frames. These commands
do the same on one machine. Two runs render half the frames each, and `umbra
encode` makes one movie of both:

```sh
umbra render <repository>/examples/cornell_box_movie.usda --frames=1..24
umbra render <repository>/examples/cornell_box_movie.usda --frames=25..48
umbra encode <repository>/examples/cornell_box_movie.usda
```

They write these files (see
[Making a movie](../apps/umbra/README.md#making-a-movie)):

```text
output/cornell_box_movie/final/
├── 1-24/              cornell_box.0001.exr to cornell_box.0024.exr
├── 25-48/             cornell_box.0025.exr to cornell_box.0048.exr
└── cornell_box.mp4    the movie of the 48 frames
```

Each run directory also holds a file of figures per frame,
`stats.<frame>.json`.

## The showcase

`showcase.usda` is the scene of the image in the repository's README, which
shows what the latest release renders. Each release changes the scene to show
what it adds. Here, it is the Cornell box, written as `showcase.exr`. For
umbra's developers, `python3 -m forge release --showcase` renders it into
`docs/images/showcase.png`.

## More scenes

The scenes above are small. Studios and companies publish larger ones in USD,
made for real films or for research. Each is under a license of its own, which
its page gives. This repository holds no copy of them.

Such a scene may hold things that umbra does not render, such as curves and
volumes. umbra leaves them out. The stats file of each frame counts them, in
`render_nodes[].sync.prim_types.unsupported` (see
[Reporting a render's figures](../apps/umbra/diagnostics.md#reporting-a-renders-figures)).

- [Walt Disney Animation Studios data sets](https://www.disneyanimation.com/data-sets/):
  data from the studio's films. Among them is the Moana Island Scene, an island
  whose plants, copied many times, make billions of pieces. It shows how a
  renderer copes with a scene as large as a film's.
- [ALab](https://dpel.aswf.io/alab/), from Netflix Animation Studios: a whole
  film scene of over 300 objects, with textures, cameras and lights. It
  is part of the Academy Software Foundation's Digital Production Example
  Library.
- [Intel's graphics research samples](https://www.intel.com/content/www/us/en/developer/topic-technology/graphics-research/samples.html):
  scenes that Intel publishes for rendering research.

[Physically Based](https://physicallybased.info/) gives the measured values of
real materials, such as gold or water. You can set them on a material of your
own. umbra renders every surface as matte, and uses the base color alone.

## Learning USD

- [OpenUSD documentation](https://openusd.org/release/index.html), from
  Pixar: the specification of the format, its schemas and its API.
