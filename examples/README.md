# examples

Scenes to try umbra with. [umbra's manual](../apps/umbra/README.md) explains
the words used here.

| Scene | What it renders |
| --- | --- |
| [`cornell_box.usda`](#the-cornell-box) | one image of a small room with a lamp |
| [`cornell_box_movie.usda`](#the-cornell-box-as-a-movie) | the same room in 48 images, which make a movie |
| [`showcase.usda`](#the-showcase) | the image of the repository's README |
| [`sunlit_room.usda`](#the-sunlit-room) | a room lit through one window, which path guiding is measured on |
| [ALab](#alab), to download | a frame of a film scene, with over 300 objects |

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
albedo, the normal and the depth. `umbra denoise` takes the noise out of its
color, and adds the result to the same file as the layer `umbraDenoise` (see
[Denoising the frames](../apps/umbra/README.md#denoising-the-frames)):

```sh
umbra denoise <repository>/examples/cornell_box.usda
```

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
├── 1-24/                                cornell_box.0001.exr to cornell_box.0024.exr
├── 25-48/                               cornell_box.0025.exr to cornell_box.0048.exr
└── cornell_box_movie-cornell_box.mp4    the movie of the 48 frames
```

Each run directory also holds a file of figures per frame,
`stats.<frame>.json`.

## The showcase

`showcase.usda` is the scene of the image in the repository's README, which
shows what the latest release renders. Each release changes the scene to show
what it adds. Here, it is the sunlit room, which path guiding renders, written
as `showcase.exr`. For umbra's developers, `python3 -m forge release
--showcase` renders and denoises it into `docs/images/showcase.png`.

## The sunlit room

`sunlit_room.usda` is a room of 6 by 3 by 5 meters, closed but for one window
of 1.2 by 1.2 meters. The sun shines through the window onto the floor, and the
blue sky shows through it:

```sh
umbra render <repository>/examples/sunlit_room.usda
```

The image has 1920 by 1080 pixels, with 256 samples in each. It is the file
`output/sunlit_room/final/default/sunlit_room.exr`.

The sun reaches the patch of floor under the window, and nothing else. The
walls, the ceiling, the table and the ball are lit by the light that the patch
sends back, and by the sky through the window. A bounce that picks its
direction from the material alone rarely finds the patch or the window, so
the room is grainy. This is the light that
[path guiding](../apps/umbra/README.md#path-guiding) learns, and the scene
it is measured on. Its render settings turn path guiding on, with
`bool umbra:pathGuiding = true`: set it to `false` to render the room without
it.

## ALab

Netflix Animation Studios ALab is a scene made as for a film: a laboratory of
over 300 objects, with textures, lights and two animated characters. The
Academy Software Foundation publishes it on
[its page](https://dpel.aswf.io/alab/). Downloading it accepts
[its license](https://dpel.aswf.io/alab/alab-license), which allows research,
development and benchmarks, among other uses. An image of the scene that you
publish must come with the copyright notice of the license.

### Downloading ALab

The scene comes in packages, which go on top of one another in one directory:

| Package | Download | What it holds | In umbra's images |
| --- | --- | --- | --- |
| Asset structure | 2 GB | how the objects make up the scene, and `entry.usda`, the file to open | needed |
| Techvar assets | 9.6 GB | the shapes, the materials, the lights, and the textures in 1K | needed; the colors of the textures do not show |
| Texture pack | 77 GB | the textures in 4K | does not show |
| Baked procedurals | 19 GB | the fur and the cloth of the two characters, mostly as curves | does not show |
| Trailer cameras | 0.5 MB | the cameras of ALab's trailer | for a camera of your choice |

umbra does not read the color of a surface from a texture, and does not render
curves. So the texture pack and the baked procedurals change nothing in its
images. The steps below get the whole scene all the same, for other renderers
and to work on umbra itself. For umbra's images alone, leave those two out.

Keep 220 GB free for the whole scene. It takes 110 GB once the zip files are
deleted. Without the two packages, 25 GB are enough.

1. Make a directory for the scene, and download the asset structure into it
   with git:

   ```sh
   mkdir alab
   cd alab
   git clone --branch v2.3.0 --depth 1 https://github.com/DigitalProductionExampleLibrary/ALab repo
   ```

2. Download the other packages. `wget -c` goes on with a download that was cut
   short, when you run it again:

   ```sh
   wget -c https://dpel-assets.aswf.io/usd-alab/alab-techvars.v2.2.0.zip
   wget -c https://aswf-dpel-assets.s3.amazonaws.com/usd-alab/alab-textures.v2.2.0.zip
   wget -c https://dpel-assets.aswf.io/usd-alab/alab-procedurals.v2.2.0.zip
   wget -c https://dpel-assets.aswf.io/usd-alab/alab-cameras.v2.2.0.zip
   ```

3. Put them in place, with the script that ALab brings. To leave a package out,
   leave out its option. You can then delete the zip files:

   ```sh
   python3 repo/install_optional_packages.py --output repo \
     --techvar alab-techvars.v2.2.0.zip \
     --texture_pack alab-textures.v2.2.0.zip \
     --baked_procedurals alab-procedurals.v2.2.0.zip \
     --cameras alab-cameras.v2.2.0.zip
   ```

### Rendering ALab

ALab does not say which images to make. So write a small scene that adds this
to it. Save it as `alab.usda`, in the directory `alab`, next to `repo`:

```usda
#usda 1.0
(
    metersPerUnit = 0.01
    upAxis = "Y"
    startTimeCode = 1004
    endTimeCode = 1057
    timeCodesPerSecond = 24
    framesPerSecond = 24
    renderSettingsPrimPath = "/Render/final"
    subLayers = [
        @./repo/ALab/entry.usda@
    ]
)

def Scope "Render"
{
    def RenderSettings "final"
    {
        rel camera = </root/camera01/GEO/renderCam_hrc/renderCam_buffer/renderCam_srt/renderCam>
        int2 resolution = (3840, 1608)
        int umbra:samplesPerPixel = 256
        float umbra:dicingRate = 4
        rel products = </Render/beauty>
    }

    def RenderSettings "check"
    {
        rel camera = </root/camera01/GEO/renderCam_hrc/renderCam_buffer/renderCam_srt/renderCam>
        int2 resolution = (960, 402)
        int umbra:samplesPerPixel = 16
        float umbra:dicingRate = 4
        rel products = </Render/beauty>
    }

    def RenderProduct "beauty"
    {
        token productName = "alab.exr"
        rel orderedVars = </Render/color>
    }

    def RenderVar "color"
    {
        uniform string sourceName = "color"
    }
}
```

It holds two render settings. `check` makes a small, noisy image, which shows
whether the scene is in place. `final` makes a 4K image. Render one frame with
each, from the directory `alab`:

```sh
umbra render alab.usda --render-settings=check --frames=1004
umbra render alab.usda --render-settings=final --frames=1004
```

They write `output/alab/check/1004-1004/alab.exr` and
`output/alab/final/1004-1004/alab.exr`. On a processor of 32 cores, they took:

| Render settings | Time | Time without the baked procedurals | Memory |
| --- | --- | --- | --- |
| `check` | 1 min 36 s | 25 s | 8.3 GiB |
| `final` | 4 min 35 s | 3 min | 77 GiB |

The baked procedurals take over a minute to open, although umbra leaves their
curves out.

On a machine with less memory, raise `umbra:dicingRate`, which cuts the smooth
surfaces into fewer triangles, or lower `resolution`.

ALab has 54 frames, 1004 to 1057, and `umbra render` without `--frames`
renders them all. To make a movie of them, name the product `alab.$F4.exr`, so
that each frame has a file of its own. Then `umbra encode` works as for
[the Cornell box](#the-cornell-box-as-a-movie).

The image differs from the pictures on ALab's page. The surfaces whose color
comes from a texture, which are most of them, are gray. The image is also dark,
so raise the exposure in the viewer. umbra warns about the rest that it leaves
out, such as the displacement of the materials, which would raise fine relief on
the surfaces.

## More scenes

Studios and companies publish other large scenes in USD, made for real films or
for research. Each is under a license of its own, which its page gives. This
repository holds no copy of them.

Such a scene may hold things that umbra does not render, such as curves and
volumes. umbra leaves them out. The stats file of each frame counts them, in
`render_nodes[].sync.prim_types.unsupported` (see
[Reporting a render's figures](../apps/umbra/diagnostics.md#reporting-a-renders-figures)).

- [Walt Disney Animation Studios data sets](https://www.disneyanimation.com/data-sets/):
  data from the studio's films. Among them is the Moana Island Scene, an island
  whose plants, copied many times, make billions of pieces. It shows how a
  renderer copes with a scene as large as a film's.
- [Intel's graphics research samples](https://www.intel.com/content/www/us/en/developer/topic-technology/graphics-research/samples.html):
  scenes that Intel publishes for rendering research.

[Physically Based](https://physicallybased.info/) gives the measured values of
real materials, such as gold or water. You can set them on a material of your
own. umbra renders every surface as matte, and uses the base color alone.

## Learning USD

- [OpenUSD documentation](https://openusd.org/release/index.html), from
  Pixar: the specification of the format, its schemas and its API.
