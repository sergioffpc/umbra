# umbra

This manual shows how to use the `umbra` command, task by task. Other
documents cover the rest:

- how to install umbra: the repository's [README](../../README.md#install);
- how to read its messages, its stats report, its hints and its crash
  reports: [diagnostics.md](diagnostics.md);
- how to render a job across many machines:
  [penumbra's manual](../penumbra/README.md).

`umbra help` lists the commands. `umbra help <command>` lists every option of
one command. The sections below show the options each task needs.

## Contents

- [The environment umbra needs](#the-environment-umbra-needs)
- [Completing commands in bash](#completing-commands-in-bash)
- [Rendering a scene](#rendering-a-scene)
- [Preparing a scene](#preparing-a-scene)
- [Where a render writes](#where-a-render-writes)
- [Choosing the devices](#choosing-the-devices)
- [Rendering a range of frames](#rendering-a-range-of-frames)
- [Checking a render without rendering it](#checking-a-render-without-rendering-it)
- [Making a movie](#making-a-movie)
- [Reading a run's figures](#reading-a-runs-figures)
- [Watching a render](#watching-a-render)
- [Suspending and cancelling a render](#suspending-and-cancelling-a-render)
- [Resuming a render](#resuming-a-render)
- [Running umbra on a farm](#running-umbra-on-a-farm)
- [Clusters](#clusters)
- [Exit status](#exit-status)

## The environment umbra needs

umbra needs `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1` in its environment.
With it, OpenUSD names a stage's native instance prototypes the same way in
every process. Each render node of a cluster opens the stage, so the render
nodes then agree on the prims inside the prototypes.

OpenUSD reads the variable as its libraries load, before umbra runs any
code. So umbra cannot set the variable for itself. `umbra devices`, `render`,
`join` and `encode` stop with a usage error (exit status 2) when it is unset
or holds anything but 1. The release image and the devcontainer set it.
Elsewhere, set it once in the shell:

```sh
export USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1
export TF_ENV_SETTING_ALERTS_ENABLED=0
```

The second variable is optional. At every start, OpenUSD prints three lines
for a setting the environment overrides, the first variable included. The
second variable silences them. The release image sets it too.

## Completing commands in bash

bash completes umbra's commands and their options. It also completes the
value of an option or argument:

- a value from a fixed set;
- a scene, for a scene: a `.usd`, `.usda`, `.usdc` or `.usdz` file;
- a directory, for a directory.

bash does this once it has sourced the script that `umbra completion bash`
prints. To enable it in the current shell:

```sh
source <(umbra completion bash)
```

Add that line to `~/.bashrc` to enable it in every shell. Or install the
script where bash-completion finds it:

```sh
umbra completion bash > ~/.local/share/bash-completion/completions/umbra
```

The release image carries the script as
`/usr/share/bash-completion/completions/umbra`, for an image built on it
that has a shell. The devcontainer enables it for the umbra it builds.

## Rendering a scene

```sh
umbra render scene.usda
```

A run writes its render products into its run directory. Each product takes
the name the stage's render settings give it (see
[Preparing a scene](#preparing-a-scene)). On stderr, the run shows the
devices it renders on and the progress of each phase. On a terminal, a line
under the phase's line shows the CPU and the memory: how busy umbra keeps
the CPUs it may use, how long a quota held it back or it waited for a CPU,
and the share of its memory limit it holds. On a machine with GPU devices,
a line below it shows the GPUs: how busy they are, how long their power or
thermal limit slowed them, the share other processes took, and the VRAM in
use. A line below shows the machine's IO: the rates read and written, ↓ in
and ↑ out, of its `disk` and its `network`, and the share of the last
second spent waiting on each, `N% blocked`:

```text
Rendering output/cornell_box/final/default/cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
  cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
  gpu 88% busy, 9% throttled, 15% others · vram 80%
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, 60% blocked
```

The figures are the machine's and its cgroup's, not umbra's alone. So a
disk that another process keeps busy shows too. [The machine's IO under a
phase](diagnostics.md#the-machines-io-under-a-phase) says what each figure
means. [The GPUs under a phase](diagnostics.md#the-gpus-under-a-phase) says
the same of the GPU line.

Under a render phase, a line for each device of the run follows: the share
of the last second it waited for passes, its memory in use, and why its
clocks slow down, if they do. `umbra render` shows the devices of every
render node, remote ones included:

```text
  render-01 cpu1   3% waiting, ram 62%, throttled: thermal
  render-02 gpu0  48% waiting, vram 29%
```

[The render devices under a render
phase](diagnostics.md#the-render-devices-under-a-render-phase) says what
each figure means.

A figure that holds the render back is drawn in reverse video: a share
blocked, throttled, under pressure, stalled or waiting from 25% of the last
second, and a device's `throttled: <reason>`. The eye then finds the
bottleneck without reading every line. Here `[...]` stands for the reverse
video:

```text
  cpu 94% busy, 12% throttled, [31% pressure] · ram 68%, 3% stalled
  render-01 cpu1   3% waiting, ram 62%, [throttled: thermal]
```

[The bottleneck's mark](diagnostics.md#the-bottlenecks-mark) says when a
figure is marked.

The repository's reference scene is the Cornell box. It renders a 512×512
image into `output/cornell_box/final/default/cornell_box.exr`. The image
holds the color, albedo, normal, depth and denoised color:

```sh
umbra render examples/cornell_box.usda
```

`--render-settings=<name>` renders with another RenderSettings prim than the
one the stage names. It takes the prim's name: `final` for
`def RenderSettings "final"`.

## Preparing a scene

A stage, and every layer it sublayers, references or payloads, is one of
two kinds of file:

- a USD file: `.usd`, `.usda`, `.usdc` or `.usdz`;
- an Alembic file: `.abc`.

OpenUSD reads an Alembic file's transforms, geometry and cameras as prims.
They are animated over the archive's time samples, at 24 time codes per
second. umbra reads Alembic's Ogawa archives, its format since Alembic 1.5.
It does not read the legacy HDF5 archives.

An Alembic file holds no render settings. A stage that is an Alembic file
thus opens but does not render. Reference or sublayer it from a `.usda`
that authors the render settings:

```usda
#usda 1.0
(
    renderSettingsPrimPath = "/Render/final"
)

def "shot" (references = @shot010.abc@) {}

def Scope "Render"
{
    # The RenderSettings "final", a camera, its products and vars.
}
```

umbra renders a stage through its `UsdRender` settings:

- **Render settings**: the prim that `--render-settings` names, or else the
  one the stage's `renderSettingsPrimPath` names. umbra looks for a
  RenderSettings prim of that name anywhere among the prims of the scene's
  layers, outside its payloads. Settings inside a payload are chosen through
  the stage's `renderSettingsPrimPath`. The name must be one prim's alone. A
  name that no RenderSettings prim has, or that several have, is refused, with
  the names or the paths found. The settings must name a camera. umbra honors
  `disableMotionBlur` and `disableDepthOfField`.
- **Render products**: umbra writes each product as the OpenEXR file its
  `productName` names (`.exr` only). A relative name is relative to the run
  directory (see [Where a render writes](#where-a-render-writes)). umbra
  creates the file's directories. In the name, `$F` expands to the whole
  frame, `$F4` to the frame zero-padded to 4 digits, and `$FF` to the exact
  frame. Settings with no product render one product with its color. That
  product is `<scene>.<frame>.exr`, or `<scene>.exr` at the default time.
- **Render vars**: the raw sources `color`, `albedo`, `normal`, `depth` and
  `denoised`. The source name defaults to the var's name. Channels are half,
  or float when the var's `dataType` is a float type. umbra writes `lpe` and
  `primvar` vars as 0, with a warning. A `primvar` var has as many channels
  as its `dataType` has components. umbra leaves out a `primvar` var whose
  `dataType` has more than 4 components (`matrix3d`, `matrix4d`, `frame4d`),
  with a warning. It leaves out every other var with a warning too.
- **`umbra:samplesPerPixel`**: the samples per pixel, on the render product
  or else the render settings. The default is 64.
- **`umbra:dicingRate`**: on the render settings, the longest a triangle's
  edge of a subdivision surface may look from the camera, in pixels. The
  default is 1.

What umbra renders:

- **Meshes**: subdivision surfaces included (Catmull-Clark, Loop and
  bilinear), with their holes and numeric primvars. Meshes may be skinned by
  UsdSkel, and instanced natively or by point instancers. Implicit surfaces
  (sphere, cube, cylinder, cone, capsule, plane) render as meshes. umbra
  leaves out curves, points and volumes, with a warning.
- **Light**: light travels from a light to the camera, by way of any number
  of surfaces. Lights absorb what reaches them.
- **Lights**: UsdLux sphere, rect, disk and cylinder lights. umbra honors
  their intensity, exposure, color, color temperature, cone, and
  `normalize`. Some parts of a light render in a simpler form, each with a
  warning:
  - umbra spreads the light of an IES profile evenly over the light's
    directions;
  - umbra leaves out the texture of a rect light or a dome light.

  A sphere light with `treatAsPoint`, or of radius 0 with `normalize`, is a
  point light. Some lights light nothing, with a warning: emissive meshes
  (MeshLightAPI), and the other lights without an area. umbra ignores
  these controls, with a warning: light filters, light linking, shadow
  controls, `diffuse` and `specular`, `shaping:focus`,
  `shaping:cone:softness` and `shaping:ies:angleScale`.
- **Materials**: every surface is matte, in its material's base color. For a
  UsdPreviewSurface, the base color is its diffuse color. For a MaterialX
  standard, OpenPBR or glTF surface, it is the surface's base color. These
  render as 18% gray:
  - a base color that is textured or read from a primvar;
  - a mesh without a material;
  - a material that umbra cannot translate, with a warning.
- **Cameras**: perspective and orthographic cameras. umbra honors their lens
  (focal length, aperture, f-stop and focus distance), physical exposure and
  shutter. umbra samples prims that move within the shutter over it.
- **Frames**: `--frames` and `--step` choose the time codes. By default, a
  run renders from the stage's start time code to its end time code. Each
  frame has noise of its own, drawn by its place among the run's frames. Two
  runs over different frames may thus give the same time code different
  noise.

## Where a render writes

Every run writes into a run directory of its own,
`<root>/<scene>/<settings>/<frames>/`:

- `<root>` is `output/`, in the directory umbra runs in, or the directory
  `--root=<dir>` names.
- `<scene>` is the scene file's name without its extension: `shot010` for
  `shot010.usda`.
- `<settings>` is the name of the RenderSettings prim the run uses: `final`
  for `/Render/final`.
- `<frames>` is the frames the run renders: the first and last time codes
  of `--frames`, or of the stage without it. `x<step>` follows them when
  `--step` is not 1: `1-24`, `1-24x2`. A stage with no time codes and no
  `--frames` renders its default time alone, into `default`.

A preview and a final render of one scene thus sit side by side. So do the
tasks of a render farm that share one `--root` on a shared disk, each
rendering frames of its own. Each run has its own run directory, checkpoint
and report. No run refuses or deletes another's files.

A run directory holds these files:

- each render product, where its `productName` says, relative to the run
  directory;
- one `stats.<frame>.json` per frame (see
  [Reporting a render's figures](diagnostics.md#reporting-a-renders-figures));
- the `checkpoint`, while the run renders (see
  [Suspending and cancelling a render](#suspending-and-cancelling-a-render)).

A product whose `productName` is an absolute path is written there, outside
the run directory. `umbra encode` writes each product's movie beside the run
directories, in `<root>/<scene>/<settings>/` (see
[Making a movie](#making-a-movie)).

```sh
umbra render shot010.usda --render-settings=final   # into output/shot010/final/<start>-<end>/ of the stage
umbra render shot010.usda --frames=1..24            # into output/shot010/<settings>/1-24/
umbra render shot010.usda --frames=25..48 --step=2  # into output/shot010/<settings>/25-48x2/
umbra render shot010.usda --root=/mnt/renders       # into /mnt/renders/shot010/<settings>/<frames>/
```

What the run directory holds decides what a run does. No option changes
that:

| The run directory | The run |
| --- | --- |
| is missing or empty | starts from its first frame. |
| holds a `checkpoint` | resumes from it (see [Resuming a render](#resuming-a-render)). |
| holds anything else | is refused with a usage error, before it renders anything. |

Anything else may be the frames and stats of a run that completed or was
cancelled. It may be the files of a run that crashed before its first
checkpoint, or files you put there. The usage error names the run directory
and says to remove it to render again. umbra never deletes a file of yours.
It never deletes a frame it cannot tell is finished. On a cluster, only the
coordinator node writes files.

## Choosing the devices

```sh
umbra devices                                  # the devices umbra can render on
umbra render scene.usda --devices=cpu0,gpu0    # render on these only
```

A device is a CPU NUMA node (`cpu0`, `cpu1`, …) or an NVIDIA GPU (`gpu0`,
`gpu1`, …). `umbra devices` lists every NUMA node and every GPU. It says
which GPUs umbra can use. By default a run uses every NUMA node and every
GPU umbra can use, and they share each frame's work. CPU and GPU devices
compute the same light, so a frame they share is one image.
`--devices=gpu0` renders on the first GPU alone.

`umbra render` runs as two processes:

- a coordinator node, which reads the render settings and hands out each
  frame's sample passes. It gathers what the render node rendered, then
  denoises and writes the images.
- a render node, which the coordinator node starts itself. The render node
  opens the scene and renders on the devices `--devices` names.

The two processes share no memory. They talk over TCP on the machine's
loopback, as the render nodes of a cluster talk over the network (see
[Clusters](#clusters)).

On a terminal, the coordinator node alone writes while the progress shows.
Its render node writes through it, over a pipe: the coordinator node shows
each of the render node's lines above the progress lines. Off a terminal,
and with `-q`, nothing is drawn in place, and both processes write on the
same stderr.

## Rendering a range of frames

```sh
umbra render scene.usda --frames=1..24             # time codes 1 to 24, both included
umbra render scene.usda --frames=12                # one frame
umbra render scene.usda --frames=1..24 --step=2    # every other time code
```

By default, a run covers the stage's start to end time codes. Put `$F4` in a
product's name to write each frame to its own file. A run of several frames
needs a frame token in every product's name. Without one, each frame would
write over the last. umbra then refuses with a usage error before anything
renders. A run of one frame may name its product without a frame token.

Each file of a frame holds two OpenEXR attributes that place it among the
run's frames:

- `frame`: its time code;
- `framesPerSecond`: the stage's `timeCodesPerSecond`, as an exact
  fraction. It is 24 when the stage authors neither `timeCodesPerSecond`
  nor `framesPerSecond`.

umbra turns the rate into a fraction this way:

- An integer rate is itself over 1: `24/1`.
- A rounded decimal within 0.002 of an NTSC rate is that rate's exact
  fraction. 23.976 is `24000/1001`, and 29.97 is `30000/1001`. So are 59.94,
  47.952 and 119.88.
- Any other rate is the closest fraction with a denominator of at most
  1000. That fraction is exact for up to three decimals: 12.5 is `25/2`.
- Some rates have no such fraction: 0, a negative rate, a rate below 1/2000
  and a rate above a million. A run with such a rate warns, and its files
  carry `frame` alone.

```sh
oiiotool --info -v output/scene/final/1-24/frame.0001.exr    # shows frame and framesPerSecond
```

Every file also holds OpenEXR's `chromaticities`. They say that the file's
colors are ACEScg: the primaries AP1 and the white of ACES. A viewer that
reads them shows the colors right without being told.

## Checking a render without rendering it

```sh
umbra render shot010.usda --frames=1..5 --step=2 --root=/mnt/renders --dry-run
```

`--dry-run` checks a run without rendering it. It takes every option of
`umbra render`.

It opens the stage and its render settings without loading payloads, so it
is quick. It makes every check a run makes before it renders. For example,
it checks that the settings exist, and that a run of several frames has a
frame token in every product.

It writes nothing and creates no directory. It does not look at the run
directory, nor at `--devices`, which belong to the machine that renders.

It exits with 0 when the run would start. It exits with 2 when the run would
not start, with the message the run would give. On stdout, it prints one
line of JSON with what it resolved:

```json
{"version":"0.5.0","commit":"0fcdbdb02ceb9c4e1d2a7b3f8e6d5c4b3a291807","scene":"shot010","settings":"final","directory":"/mnt/renders/shot010/final","frames":[1.0,3.0,5.0]}
```

- `version` and `commit` are umbra's build, as `umbra version` prints it.
  The commit is in full. It ends in `-dirty` when the tree had changes, and
  is `unknown` when the build had no git checkout. penumbra refuses a line
  of another build than its own.
- `directory` is `<root>/<scene>/<settings>`, absolute. It is the parent of
  the run directories (see [Where a render writes](#where-a-render-writes)).
- `frames` are the time codes the run would render, after `--step`. Without
  `--frames`, they cover the stage's range. They are `[null]` for a stage
  that renders its default time alone.

A render farm checks a job this way before it queues it.

## Making a movie

```sh
umbra render shot010.usda --frames=1..120      # output/shot010/<settings>/1-120/beauty.0001.exr, ...
umbra render shot010.usda --frames=121..240    # output/shot010/<settings>/121-240/beauty.0121.exr, ...
umbra encode shot010.usda                      # output/shot010/<settings>/beauty.mp4, of frames 1 to 240
```

`umbra encode` turns the frames of completed runs into one movie per render
product. A movie is HDR10 AV1 in an MP4 file, to play in any player or
browser.

`umbra encode` takes the scene and the options of the runs it encodes:
`--render-settings=<name>` and `--root=<dir>`. It finds their directory,
`<root>/<scene>/<settings>/`, as `umbra render` does. It joins every run
directory there that is named after frames, as `umbra render` names one. The
frames of a render farm's tasks thus make one movie, though each task
renders into a run directory of its own.

`umbra encode` reads only the stage's render settings, without loading its
payloads. The scene must still be there.

For each product whose `productName` has a frame token, `umbra encode`
gathers the product's frames from every run directory. It writes the movie
beside the run directories. The movie takes the product's file name without
its frame token and extension: `beauty.$F4.exr` makes `beauty.mp4`. A
product without a frame token holds one image, which makes no movie. umbra
leaves it out with a warning. Settings without products render
`<scene>.<frame>.exr`, whose movie is `<scene>.mp4`.

`umbra encode` fails with a usage error (exit status 2) before it encodes
anything, when:

- no RenderSettings prim has the name of `--render-settings`, or several
  have it;
- there is no run directory of frames;
- a run directory holds a `checkpoint`: its run is suspended, failed or
  still rendering, so it has not completed;
- a product with a frame token has no frames, as after a rename in the
  scene;
- two run directories hold the same frame of a product, as when a range
  was rendered again with other frames (`1-120/` beside `1-240/`). The
  error lists the frames and the directories of each. umbra never picks
  one: delete the run directory that does not belong;
- a frame lacks `frame` or `framesPerSecond`;
- the frames disagree on their rate, display window or pixel aspect ratio;
- the display window's width or height is odd;
- frames are missing between the first and the last. The error lists them
  with the run directories it searched;
- a movie it would write exists. umbra never replaces one. The error names
  each movie there and says to remove it to encode it again.

The movie plays at `framesPerSecond` over the time codes between two frames.
Take frames rendered with `--step=2` from a stage of 24 time codes per
second. They play at 12 frames per second, so the movie lasts as long as the
animation. No option sets the rate.

Each picture is the frames' display window, with their pixel aspect ratio.
It is black where the data window does not reach. The picture shows one
layer of the product:

1. the layer `--layer=<name>` names, if given;
2. else the denoised color var, whose `sourceName` is `denoised`, whatever
   its prim is named;
3. else the color var.

The colors go through OpenColorIO's display `Rec.2100-PQ - Display` and its
view `ACES 2.0 - HDR 1000 nits (P3 D65)`. The config is the one `$OCIO`
names, or else OpenColorIO's built-in CG config. The view maps the scene's
light to at most 1000 cd/m² in the P3-D65 gamut. The display encodes it with
PQ.

The movie is 10-bit Y′CbCr 4:2:0 with BT.2020's matrix, in limited range. It
is flagged as BT.2020 primaries and PQ. It carries the view's mastering
display (P3-D65, 0.0001 to 1000 cd/m²). It also carries the MaxCLL and
MaxFALL measured over its pictures. So a first pass reads every frame, and
the second pass encodes them. An HDR screen shows the highlights. On an SDR
screen, the player tone-maps the movie.

libaom encodes at a constant quality, `cq-level` 20, with `cpu-used` 6. It
encodes rows in parallel, on every hardware thread. The values are fixed:
they keep a render's noise and gradients free of visible artifacts.

`umbra encode` writes the movie into its name with `.tmp` appended. It
renames the file when the movie is complete, so a failed encode leaves
nothing behind. The progress of both passes goes to stderr. A summary line
follows, with the rate, the size, MaxCLL and MaxFALL.

### Reading a movie

ffprobe, FFmpeg's tool, reads what `umbra encode` wrote: the codec, the
picture's size and format, its colors, the rate and the frame count. The
development image carries it. umbra's release image does not, and any
other ffprobe reads the movie as well.

```sh
ffprobe -v error -of default=noprint_wrappers=1 \
  -show_entries stream=codec_name,width,height,pix_fmt,color_range,color_space,color_primaries,color_transfer,r_frame_rate,nb_frames:format=duration \
  output/shot010/final/beauty.mp4
```

For a movie of 240 frames of 1920 by 1080 at 24 frames per second, it
prints:

```text
codec_name=av1
width=1920
height=1080
pix_fmt=yuv420p10le
color_range=tv
color_space=bt2020nc
color_primaries=bt2020
color_transfer=smpte2084
r_frame_rate=24/1
nb_frames=240
duration=10.000000
```

These are the movie's HDR10 flags: 10-bit 4:2:0 in limited range (`tv`),
BT.2020's matrix and primaries, and PQ (`smpte2084`).
`ffprobe -v error -show_streams <movie>` shows every figure of the stream.
Its side data holds the mastering display and the content light levels,
MaxCLL and MaxFALL.

[mpv](https://mpv.io) plays the movie, tone-mapped on an SDR display:
`mpv output/shot010/final/beauty.mp4`. Neither umbra's release image nor
its development image carries it: install it where you watch.

## Reading a run's figures

`umbra stats` shows the figures that a scene's runs wrote into their stats
files. It shows where the time and the memory went, phase by phase, and on
which render node and device. It finds the runs as `umbra encode` does: in
`<root>/<scene>/<settings>/`, with `--root` and `--render-settings` as
`umbra render` takes them. A render ends with the command for its scene,
and the options it was given:

```text
Stats: umbra stats examples/cornell_box.usda
Stats: umbra stats shot010.usda --render-settings=final --root=/mnt/renders
```

```sh
umbra stats shot010.usda                          # the runs' totals, and their frames' spread
umbra stats shot010.usda --frame=12               # frame 12 in detail
umbra stats shot010.usda --frame=12 --node=2      # render node 2 of frame 12
umbra stats shot010.usda --render-settings=preview
umbra stats shot010.usda --json | jq '.totals'
```

`umbra stats` joins every run directory of the settings: each run of
frames, and the run of the default time, whose frame is `default`. So the
tasks of a render farm, `1-24/` and `25-48/`, show as one run. A frame
that two run directories hold is a usage error. The error lists the frames
and the directories of each, as `umbra encode`'s does: delete the run
directory whose frames do not belong. A run that holds a checkpoint is
suspended, failed or still rendering. It joins with the frames whose stats
files exist, and the totals name it with how many it has written:

```text
  runs not completed: 25-48 (12 of 24 frames)
```

One frame joined, or the frame of `--frame`, shows in detail. Each line holds one
figure, or one subject with its qualifiers:

```text
Run: examples/cornell_box.usda, /Render/final, umbra 0.5.0
Frame default: 9.34 s
  render: 8.50 s (91%)
  denoise: 753 ms (8%)
  write: 88 ms (1%)
  peak RSS: 542 MiB, coordinator node
Product output/cornell_box/final/default/cornell_box.exr
  pixels: 262,144
  samples per pixel: 256
  films: 9
  denoise: 753 ms, cpu
  write: 88 ms, 1.84 MiB, 5 vars, 15 channels, zip
  write IO: blocked 0 ms, 0 major faults, 0 B read, 1.84 MiB written
Render node 1 (render-01)
  passes: 256, 30.2 passes/s
  films: 9 films, 108 MiB received, 13.3 MB/s, every 1.00 s, cost 21 ms
  film wait: 5 ms
  aside wait: 0 ms
  time: 9.33 s
  load: 4 ms, 1 layer, 35 prims, 8.79 KiB
  load IO: blocked 0 ms, 0 major faults, 0 B read, 0 B written
  sync: 12 ms, 17 prims, 30 triangles, 6.52 KiB copied
    prims: meshes 7 in 4 ms, materials 7 in 1 ms
  commit: 2 ms
  peak RSS: 173 MiB
  memory: 166 MiB RSS, 6.52 KiB host copies, 166 MiB uncounted (100%)
    host copies: 576 B points, 540 B indices, 432 B primvars, 1 KiB instances, 3.36 KiB materials, 512 B lights, 136 B cameras
  system: 12 CPUs, 1 major fault, memory stalled 0 ms, throttled 0 ms
  Device cpu0 (cpu): fits
    commit: 2 ms, 35.9 KiB held, 16.2 KiB copied, copy 0 ms
    held: 1.75 KiB points, 9.57 KiB indices, 1.75 KiB primvars, 2.25 KiB instances, 6.15 KiB materials, 844 B lights, 440 B cameras, 13.1 KiB structures
    structures: 8 rebuilt, 0 refit, 0 kept, 1 ms
    TLAS: 8 instances, 0 ms
    passes: 256 passes in 126 batches, each 67 ms
    rays: 268.4M, 4.0 per sample, 31.7 Mrays/s (camera 25%, bounce 50%, shadow 25%)
    waiting: 853 ms (9%)
```

The frame's time comes first, split by phase. Then come each product, each
render node and each of its devices, and last the frame's hints. A lost
render node shows only what the coordinator node measured of it. A line
whose figures the file lacks is left out. A device's `rays` line gives the
rays it traced, their rays per sample and their rate over its busy time,
then each kind's share. Rays per sample tell how deep the paths went. NFS and
SMB mounts that moved
bytes end the `load IO` and `write IO` lines: `1.2 GiB read from network
mounts, 4 MiB written to network mounts`. An IO line ends with its rate:
the bytes it moved over its time blocked on IO. The network bytes are the
machine's, so another process's traffic on the same mounts counts too. The
films line gives the bytes received over the render's time, except for a
lost render node. A rate over no time is left out. [Reporting a render's
figures](diagnostics.md#reporting-a-renders-figures) says what each figure
means.

A render node's `prims` line, under its `sync`, gives the prims synced by
type, each with its work summed across the threads that sync in parallel.
A type with no prim synced is left out.

A render node's `memory` line gives its RSS once its devices commit the
frame, while the host copies are still held. Then come the host copies,
and the part of the RSS that no figure counts, with its share. The
uncounted bytes are the RSS less the host copies and what the CPU devices
hold. They hold the USD stage, Hydra, OSL and what the libraries keep for
themselves. A GPU's memory is not in the RSS. The line below gives the host
copies by kind. A device's `held` line gives the bytes it holds by kind.
They sum to its held bytes. The kinds are those of the host copies, then
`textures`, `structures` (the acceleration structures), `films` and
`paths`. A kind of no bytes is left out. A device allocates its film and
paths at its first render, so they show from the second frame on. The peak
RSS is a maximum over the process, so it does not compare with these.

Several frames show their totals by phase, and the runs not completed.
Then they show how the frames' times spread: their median, their 95th
percentile and their range, with a sparkline of the times below, one column
per frame. The render times follow the same way. The frames over 1.5 times
the median are named, the first eight of them. The slowest frame and the
coordinator node's largest peak memory come next. The IO follows, summed
over the frames: the loads, the writes and the bytes received in films. The
hints end the text, one for each rule that fired:

```text
Run: shot010.usda, /Render/final, umbra 0.5.0
Frames 1 to 48: 48 frames in 51.98 s
  render: 25.90 s (50%), 539 ms per frame
  denoise: 25.12 s (48%), 523 ms per frame
  write: 582 ms (1%), 12 ms per frame
  rays: 9.7G, 3.6 per sample, 374.3 Mrays/s
  frame time: median 1.08 s, 95th percentile 1.15 s, 836 ms to 1.18 s
    ▃▆▆▆▇▆▆▆▆▆▇██▇▆▇▇▆▆▆▇▇▆▆▆▆▆▆▆▆▆▆▆▇▇▇▇█▇▇▇▆▆▆▅▆█▁
  render time: median 537 ms, 95th percentile 585 ms, 402 ms to 614 ms
    ▁▆▅▅▆▅▅▅▅▆▅▇█▆▆▅▇▆▆▅▅▇▆▅▆▅▅▆▆▆▅▅▅▆▆▆▆▇▆▆▆▆▆▆▆▆▆█
  frames over 1.5× the median: none
  slowest frame: 12, 1.18 s
  peak RSS: 399 MiB, coordinator node, frame 45
  load IO: blocked 0 ms, 0 B read, 0 B written
  write IO: blocked 0 ms, 0 B read, 25.6 MiB written
  films: 144 MiB received, 5.8 MB/s
hint: umbra's threads waited for a CPU 499 ms of the frame's 1.70 s (29%), while umbra used 9.6 of the 12 CPUs it may run on: other processes took the rest.
      Find the processes that take the CPUs, or render with umbra alone on the machine:
      top -o %CPU
      in 47 of 48 frames, as in frame 2, the slowest
```

A hint's figures are those of its frame, so a rule fires a different hint
in each frame. The run shows one hint for each rule: the one of the slowest
frame that fired it. The last line counts the frames that fired the rule.
A frame's detail shows one hint for each rule too. Every hint is in
`--json`.

A sparkline's lowest block, ▁, is its least column, and its highest, █,
its most. So it magnifies the differences between frames: read their size
on the line above it. A run of more than 64 frames shares each column among
consecutive frames, and the column draws the most time among them. Each
frame's time is in `--json`.

`--frame` takes a frame's time code, or `default` for a run of the default
time. `--node` takes a render node's number, and needs one frame. `--json`
writes one JSON object: the files' reports as they are, under `frames`, and
their `totals`. The totals give the `frames`, their `seconds`,
`render_seconds`, `denoise_seconds` and `write_seconds` summed, the rays
summed by kind, `rays_camera`, `rays_bounce` and `rays_shadow`, and the
largest `peak_rss_bytes`. They also give the IO summed:
`load_blocked_seconds`, `load_read_bytes`, `load_written_bytes`,
`load_network_read_bytes` and `load_network_written_bytes`, the same five
for `write_`, and `received_bytes`. A figure no frame holds is left out.

`umbra stats` reads the files of a run that is still rendering, too. It
shows the frames that run has finished. It reads only the files of the
schema its build writes, and names the schema of any other. Without
`--render-settings`, it reads the stage's render settings from the scene's
layers, without their payloads. It touches no device. It fails (exit
status 1) for a scene it cannot read, such as a run directory or a stats
file. It fails with a usage error (exit status 2) when the settings hold no
run, naming the `umbra render` command that renders one. It does the same
for runs with no stats file, a file that is not JSON, or a frame or render
node the runs lack.

### Comparing two runs

`--compare`, `--compare-render-settings` and `--compare-root` compare the
runs with a base: the same scene rendered before a change, or by another
build. It answers whether the change made the render faster or slower, and
in which phase. The three give the base's scene, render settings and root.
Each defaults to the runs' own, and any one of them asks for a comparison:

```sh
umbra stats shot010.usda --compare-root=before/output             # the same scene, by another build
umbra stats shot010.usda --compare-root=before/output --frame=12
umbra stats shot010.usda --render-settings=final --compare-render-settings=preview
umbra stats shot010_v2.usda --compare=shot010.usda
```

The base joins its runs as the runs do. A base that is the runs themselves,
of the same scene, render settings and root, is a usage error.

Each figure shows the run's value first, then the base's and the change:

```text
Run: shot010.usda, /Render/final
  base: umbra 0.5.0 (a1b2c3d4e5f6)
  new: umbra 0.6.0 (0fcdbdb02ceb)
Frame 1001: 27.80 s (was 31.20 s, −11%)
  render: 26.70 s (was 30.10 s, −11%) *
  denoise: 851 ms (was 845 ms, +1%)
  write: 94 ms (was 96 ms, −2%)
  sync: 2.28 s (was 2.31 s, −1%)
  commit: 1.40 s (was 3.12 s, −55%) *
  peak RSS: 1.1 GiB (was 1 GiB, +10%), coordinator node
  load blocked: 412 ms (was 301 ms, +37%)
  load network read: 1.2 GiB (was 1 GiB, +20%)
  write written: 31.6 MiB (was 31.6 MiB)
  films received: 982 MiB (was 1.1 GiB, −13%)
Device cpu0
  rate: 14.4 passes/s (was 12.5 passes/s, +15%)
  rays: 2.1G (was 2.1G), 3.6 per sample (was 3.6, 0%), 80.6 Mrays/s (was 70.1 Mrays/s, +15%)
  waiting: 300 ms (was 700 ms, −57%)
```

Frames are matched by their time code. A run of one frame shared, or the
frame of `--frame`, shows that frame in detail. Its sync and commit are
those of the slowest render node. Devices are matched by their name, and
summed over the render nodes, since the hosts may differ between the runs.
A device's rate is then the passes per second of all its namesakes. Its rays
line compares the rays it traced, their rays per sample and their rate over
its busy time. The same rays per sample at a higher rate is a faster device.
More rays per sample is a deeper scene. A device that one run alone holds is
named, with that run.

Several frames show the totals of the frames both runs hold, with their
mean per frame: render, denoise, write, sync and commit. The rays follow,
over the render's time. Then come the
slowest frame, the coordinator node's largest peak memory, the IO, and a line
per frame.
The frames that one run alone holds are named last. Three or more
consecutive frames make a range, as in `frames 25 to 30`. A base of another
scene or other render settings is named beside its build, with a warning,
and the comparison goes on.

The IO lines compare the loads' and the writes' time blocked and bytes, and
the bytes received in films, each summed over the render nodes and the
products. A figure that either run lacks, or that is zero in both, is left
out. A `*` marks a phase that took a second or more in either run, and whose
time changed by more than 5%. Over several frames, the mean time per frame
decides. A smaller change is within the noise of one render. `--json` writes
one JSON object. `base` and `new` hold each run's `run`, as its reports name
it, and its totals, with the IO named as in the totals of `--json` alone.
`frames` holds each frame's figures in both runs. `only_in_base` and
`only_in_new` give the time codes of the frames one run alone holds.
`--compare` takes no `--node`. Two runs that share no frame are a usage
error (exit status 2).

## Watching a render

umbra can show its frames in [tev](https://github.com/Tom94/tev) as they
render. tev shows the whole image from the first samples on. The noise
clears as more samples come in. Start tev first, then render with
`--display=tev`:

```sh
tev </dev/null &                                       # listens on 127.0.0.1:14158
umbra render examples/cornell_box.usda --display=tev
```

tev reads image paths from its standard input. A tev started in the
background of an interactive shell thus stops as soon as it reads from the
terminal (`Stopped (tty input)`). The `</dev/null` gives it an empty input
instead.

Each render product of each frame opens as an image in tev. The image takes
the name of the product's file and the channels of its OpenEXR file, one
layer per render var (`color`, `albedo`, `normal`, …).

tev shows the whole image each time the coordinator node folds a partial
film. A partial film holds what one render node rendered since it last sent
one (see [Clusters](#clusters)). The image is the mean of the samples folded
so far, until every sample is in. On one machine, the image changes about
once per second. On a cluster, it changes as often as the render nodes send
their partial films. A denoised var shows black until the frame is written.
The OpenEXR files are written as usual.

A URL names a tev that listens elsewhere: `--display=tev://<host>` or
`--display=tev://<host>:<port>`. The port is 14158 when it is left out. An
IPv6 host goes in brackets, as in any URL: `--display=tev://[::1]` or
`--display=tev://[::1]:9000`. Start tev with that address:

```sh
tev --hostname=127.0.0.1:9000 </dev/null &
umbra render scene.usda --display=tev://127.0.0.1:9000
```

umbra in a Podman container reaches a tev on the host as
`--display=tev://host.containers.internal`. Start tev on the host first.
If tev refuses the connection, the container's network reaches the host's
address rather than its loopback. Start tev with
`--hostname=0.0.0.0:14158` then. It then accepts any machine of the
network (see [docs/security.md](../../docs/security.md)).

umbra may fail to reach tev, or tev may stop answering for a second. umbra
then warns once and keeps rendering without showing the frames.

## Suspending and cancelling a render

A run is running from its first frame until it completes, is suspended, is
cancelled or fails. While it runs, each signal has one meaning:

| Signal | The run is | What happens | Exit status |
| --- | --- | --- | --- |
| SIGTERM, SIGTSTP (Ctrl-Z) | suspended | The coordinator node hands out no more sample passes. It asks every render node to stop. Each render node's devices finish the batch they render, and the render node sends its partial films. The coordinator node writes the frame in progress to the checkpoint. A line then says the run is suspended, and that running the same command again resumes it. umbra has exited, so there is no `fg`. | 75 |
| A first SIGINT (Ctrl-C) | still running | Nothing is cancelled. For 5 seconds, the progress line ends with a countdown, `\| Ctrl-C again within 3 s to cancel`. When stderr is not a terminal, one log line says the same. After the 5 seconds, the progress line is as before. A later Ctrl-C asks again. | |
| A second SIGINT (Ctrl-C) within 5 seconds | cancelled | Nothing of the frame in progress is written. umbra deletes the checkpoint. | 130 |
| SIGINT, SIGTERM or SIGTSTP while it suspends or cancels | unchanged | Nothing happens. Each signal says `already suspending; Ctrl-\ ends at once`, or `already cancelling; Ctrl-\ ends at once`. A Ctrl-C does not turn a suspend into a cancel. | |
| SIGQUIT (Ctrl-\\) | ended at once | umbra writes its threads' stacks and dies, without waiting for the render nodes (see [Where umbra is working](diagnostics.md#where-umbra-is-working)). The last periodic checkpoint stays. | 131 |

The coordinator node alone acts on these signals. A terminal sends Ctrl-C and
Ctrl-Z to both processes, but the render node that `umbra render` starts
ignores them. Ctrl-\ ends both. The coordinator node writes its stacks on
the terminal first, and its render node writes its own after it. The frames
written before the frame in progress stay either way.

Frames render one after another. So one frame is in progress at a time,
from its start until every sample of it is rendered. The frame before it
stays in progress until it is written. A run that completes deletes its
checkpoint. A run that fails keeps the last checkpoint it wrote. Until the
run directory is ready, a signal ends umbra as it ends any program, with
nothing written.

While it renders, umbra writes the frame in progress to `checkpoint` in the
run directory every 15 minutes. A crash thus loses at most 15 minutes of
the frame.

The checkpoint is one multipart OpenEXR file. It has no `.exr` suffix, so
that a glob of the run's images leaves it out. It holds these parts:

- one part per render var of each product of the frame in progress. The
  part is named `<product>/<var>`, with the product's index in the render
  settings (`0/color`). It holds float32 means of the samples rendered so
  far.
- one part per product, of each pixel's count of samples
  (`0/umbra:samples`).

Each part's header says what the part holds:

- `umbra:frame`, `umbra:product`, `umbra:file` and `umbra:var`;
- `umbra:samplesPerPixel`: the samples per pixel of the product;
- `umbra:passes`: the number of passes rendered;
- `umbra:passRanges`: which passes, as half-open ranges (`[0,36) [40,52)`);
- `umbra:value`, on a part that holds light, such as `color`'s. It says
  `CIE XYZ`: the part's R, G and B channels then hold CIE XYZ.

The header also names the run, so that umbra knows the checkpoint belongs
to it:

- `umbra:version` and `umbra:commit`;
- `umbra:scene` and `umbra:settings`;
- `umbra:layers`: the SHA-1 of every layer of the stage.

```sh
oiiotool --info -v output/scene/final/1-24/checkpoint    # its parts and their headers
```

umbra writes a checkpoint next to the last one. It renames the new one over
the last once it is on the disk. A crash while it writes thus leaves the
last checkpoint whole.

The coordinator node writes the checkpoint from its product films. On one
machine, they lag the render by at most a second. No render node waits for
the checkpoint. umbra warns of a checkpoint that takes more than 5% of the
interval. The run directory's disk is then slow for the size of the frame.

After a suspend or a failure, the run directory holds the checkpoint. The
same command, run again, thus resumes the run (see
[Resuming a render](#resuming-a-render)).

On a cluster, the checkpoint holds what every render node has sent the
coordinator node. It is at most a minute behind the render (see
[Clusters](#clusters)). When its run suspends, a render node looks for the
next coordinator node, as at the end of any run.

## Resuming a render

A run whose run directory holds a checkpoint continues the run that wrote
it. It does so after a suspend, a failure or a crash. Run the command that
started the run again. The run directory's name follows from the frames, so
the command finds the same run directory:

```sh
umbra render scene.usda --render-settings=final   # suspended: exit 75
umbra render scene.usda --render-settings=final   # renders the rest
```

Before it renders, the run says that it resumes. The line names the run
directory and the frame it resumes at. It says how many passes of each of
that frame's products the checkpoint holds:

```text
Resuming the run in 'output/scene/final/1-24' from its checkpoint, at frame 7, which holds 412 of the 1024 passes of output/scene/final/1-24/beauty.0007.exr
```

A run may fail to write a frame, on a disk that is full or a mount that is
gone. It fails as soon as that write fails, with the write's error. It keeps
the frame in its checkpoint. Once the disk has room, the same command
resumes at that frame.

The resumed run does this:

1. It skips the frames written before the checkpoint.
2. It starts the frame in progress from the samples the checkpoint holds.
   It renders only the samples the checkpoint does not hold.
3. It goes on to the frames after it.

Its images are those of a run that never stopped, up to the rounding of the
mean of their samples. It writes the stats files of the frames it renders.
It replaces the stats file of the frame it resumes. The render nodes, their
devices, their number and the cluster may differ from the first run's. Each
task of a render farm resumes on its own, in its own run directory.

The checkpoint's samples are of the scene as it was. So umbra resumes only
the same run. It refuses with a usage error when any of these differs from
the checkpoint's:

- umbra's version or commit;
- the scene's file;
- the render settings prim;
- a layer of the stage, by its SHA-1;
- the frames: `--frames` and `--step`.

The error names what changed. Another path may name the same scene file:
from another directory, by its absolute path, or through a symlinked
directory. A file of the same name elsewhere is another scene. Nothing
overrides the refusal, and umbra keeps the checkpoint. The error says to
remove the run directory to render again.

## Running umbra on a farm

A job scheduler runs `umbra render` as it runs any batch job. It talks to
umbra through signals and the exit status. umbra has no time limit of its
own. The scheduler decides how long a job may run, and ends it with
SIGTERM.

- **SIGTERM suspends.** umbra writes the frame in progress to the
  checkpoint and exits with 75 (see
  [Suspending and cancelling a render](#suspending-and-cancelling-a-render)).
  Running the same command again resumes the run. It may resume on this
  machine or on another that sees the same `--root` (see
  [Resuming a render](#resuming-a-render)).
- **Give it a grace period.** Between SIGTERM and SIGKILL, leave the run
  time to finish its work. Its devices finish the batch they render. The
  coordinator node gathers the partial films of its render nodes and writes
  the checkpoint. The line that starts with `Suspended:` says this is done. A
  run killed before then resumes from its last periodic checkpoint.
- **The exit status says what to do next** (see
  [Exit status](#exit-status) for every status):

  | Status | The job |
  | --- | --- |
  | 0 | completed |
  | 75 | suspended: requeue it, with the same command |
  | 1 | failed: it may be retried |
  | 2 | a usage error: a retry fails the same way |
  | 130 | cancelled |

- **Each frame's figures** are in `stats.<frame>.json` in the run
  directory (see [Reporting a render's figures](diagnostics.md#reporting-a-renders-figures)).

penumbra, umbra's own render farm manager, runs umbra this way (see
[its manual](../penumbra/README.md)). Without a scheduler, `timeout` gives a
run a budget the same way. `--preserve-status` makes `timeout` exit with
umbra's exit status rather than its own 124:

```sh
timeout --preserve-status -s TERM -k 10m 8h umbra render scene.usda   # exit 75
umbra render scene.usda                                               # the rest
```

## Clusters

A cluster is one coordinator node and the render nodes that render for it:

- The coordinator node is the `umbra render` that reads the scene's render
  settings and writes its images.
- The render nodes find the coordinator node on the network and render for
  it. They are `umbra join` on other machines, beside the render node that
  `umbra render` starts on its own.

Both name the cluster with `--cluster=<name>`. Neither has a cluster by
default, so a machine never joins a cluster nobody chose for it. Several
clusters can share a network.

```sh
umbra render scene.usda --cluster=studio    # the coordinator node of 'studio'
umbra join --cluster=studio                 # a render node of 'studio'
```

Every render node opens the scene itself, by the path the coordinator node
gives it. So the scene and every file it reads must be at the same paths on
every machine, on a file system they share. Nothing of the scene crosses the
network. Only the sample passes to render and the partial films rendered
cross it. The coordinator node refuses a render node whose scene is not the
coordinator node's, and says what differs. A layer may differ, or the `$OCIO`
color configuration. A render node that cannot open the scene leaves, and
says why.

The coordinator node announces its cluster on the local network by multicast
DNS. It announces a DNS-SD service, `studio._umbra._tcp.local`, with the
port it listens on for its render nodes. Before it announces the name, it
asks the network whether another machine has the name. If one does, the
coordinator node refuses to start, and names that machine:

```text
fatal: the cluster 'studio' has a coordinator node already, on render-01 (192.168.1.7); stop it, or give this cluster another name
```

Stop that coordinator node, or choose another name. A name is 1 to 63 bytes,
without a dot. Names compare without regard to case: `Studio` is `studio`.
When the run ends, the coordinator node withdraws its announcement.

A render node works in a loop until Ctrl-C or SIGTERM stops it:

1. It searches the network for the coordinator node of its cluster.
2. It joins the coordinator node.
3. It renders the coordinator node's scene on its own devices, until the
   coordinator node's run ends.
4. It frees what it held of the scene, and goes back to step 1.

```text
Looking for the coordinator node of cluster 'studio'
Found the coordinator node of cluster 'studio': render-01 (192.168.1.7:41234)
Render node 2 (render-02) joined the run of /mnt/projects/shot010/shot010.usda
The run of render-01 (192.168.1.7:41234) ended
The coordinator node of cluster 'studio' on render-01 (192.168.1.7:41234) withdrew its announcement
```

A render node renders on every CPU device of its machine, or on those
`--devices` names, as `umbra render` does:

```sh
umbra join --cluster=studio --devices=cpu0,cpu1
```

A render node may join at any time. It opens the scene, which may take
minutes while the others render on. It then renders the frame in progress
and the frames after it. The coordinator node says when each render node
joins, with its devices:

```text
Render node 2 (render-02) joined, with 2 devices
```

Each render node asks the coordinator node for sample passes as its devices
need them. It sends back what they rendered as a partial film, once every
film interval. The coordinator node chooses each render node's film interval
as the run goes. It chooses the shortest interval that keeps every render
node's partial films within a tenth of the coordinator node's time. The
interval is from one second to a minute.

A render node starts at one second. The coordinator node measures what each
partial film costs it, from granting the film to folding it, the network
included. Some examples:

- 4 render nodes whose partial films cost 0.3 s each: each sends one every
  12 s.
- partial films of a few milliseconds, as on one machine: each sends one
  every second.

A shorter interval keeps tev and the checkpoint closer behind the render.
Each frame's stats file reports each render node's film interval. A cluster
whose partial films would need more than a minute ends with the
`film-interval` hint (see
[Hints at the end of a run](diagnostics.md#hints-at-the-end-of-a-run)).

The coordinator node folds each product's partial films into one image, then
denoises and writes it. The images are those one machine renders, up to the
rounding of the last bits of a float. A render node started by hand on the
coordinator node's machine connects over the loopback, as the one `umbra
render` starts does.

With `--devices=none`, the coordinator node starts no render node of its own.
It renders with the render nodes that join it alone. Without `--cluster`,
none can join, so `--devices=none` without `--cluster` is an error:

```sh
umbra render scene.usda --cluster=studio --devices=none
```

The coordinator node gives up on a render node in these cases:

- the render node sends it nothing for 5 s;
- a send to the render node makes no progress for 5 s;
- the render node's connection closes.

The coordinator node waits for a render node that is slow to render. When it
gives up on one, the run goes on without it. The sample passes that render
node held go to the others. The image thus still gets every sample, and none
twice:

```text
warning: Lost render node 2 (render-02): its connection closed
```

A render node whose coordinator node is gone gives up on the run. It frees
its devices and searches again.

A run may lose its last render node. Without `--cluster`, the run writes its
checkpoint and fails. Run it again to resume it. With `--cluster`, the
coordinator node waits for another render node to join:

```text
Waiting for a render node to join
```

Ctrl-C or SIGTERM stops a render node that is rendering. The render node
leaves the run cleanly:

1. Its devices finish the batch each one holds.
2. It sends the coordinator node what it rendered.
3. The coordinator node hands out the rest again, so the image loses nothing.
4. The render node exits.

A second Ctrl-C or SIGTERM, while it leaves, ends it at once. A render node
whose device fails leaves the same way. The run goes on without it. A
warning names the render node, the device and the error.

Every machine of a cluster runs the same build of umbra. A build is one
version, built from one commit, which `umbra version --build-options` shows.
The machines render the passes of one image, and two builds may compute a
pass differently. So a coordinator node and a render node of two builds
refuse each other when the render node connects. Each names both builds.

The render node then ignores that coordinator node, with one warning. It
ignores the coordinator node until the coordinator node says goodbye, its
announcement expires, or another coordinator node takes its place. The
coordinator node warns of each render node it refuses:

```text
warning: Ignoring render-01 (192.168.1.7:41234): cannot join the coordinator node at 192.168.1.7:41234: the coordinator node is umbra 0.4.0 built from 8bf805a4c1e2d3f4a5b6c7d8e9f0a1b2c3d4e5f6 and this one is umbra 0.4.0 built from b3b881c0d1e2f3a4b5c6d7e8f9a0b1c2d3e4f5a6; every machine of a cluster runs the same build of umbra
```

Give a cluster a cluster token, so that only your machines join it. Every
machine of the cluster holds the same token. The token is at least 16
printable characters without spaces, such as one `openssl rand -hex 32`
prints. A machine reads it from one of two places:

- `UMBRA_CLUSTER_TOKEN`;
- a file named by `--cluster-token-file=<path>`, which only its owner can
  read (`chmod 600`).

A file that others can read is a usage error. So is giving both. The
coordinator node's own render node holds its token too.

```sh
(umask 077 && openssl rand -hex 32 > "$HOME/.umbra-token")
umbra render scene.usda --cluster=studio --cluster-token-file="$HOME/.umbra-token"
umbra join --cluster=studio --cluster-token-file="$HOME/.umbra-token"
```

When a render node connects, it and the coordinator node each prove that they
hold the token, without sending it. The coordinator node refuses a render
node without the token or with another. A render node never renders for a
coordinator node that cannot prove it holds the token. Each side says why.
The render node then ignores that coordinator node, as it ignores one of
another build:

```text
warning: refused a connection from 192.168.1.9:51022: the render node's proof of the cluster token is wrong: it holds another token, or replayed an old answer
warning: Ignoring render-01 (192.168.1.7:41234): cannot join the coordinator node at 192.168.1.7:41234: the coordinator node refused this render node's cluster token: the two tokens differ
```

A cluster without a token is open to any machine on the network. Both
`umbra render --cluster` and `umbra join` warn of it when they start:

```text
warning: Cluster 'studio' has no cluster token: any machine that reaches this coordinator node can join it as a render node; set UMBRA_CLUSTER_TOKEN or --cluster-token-file on every machine of it, and keep it on a private network or VPN
```

The token proves who joins. It does not encrypt what the machines send each
other, such as the scene's path and the images. It does not protect that
traffic from a peer that can change it in flight. On any network you do not
trust, run a cluster on a private network, or across a VPN such as
WireGuard or Tailscale.

`--interface=<name>` limits a machine to one network interface, for a
machine on several networks. Both commands take it. It limits the
announcement, the search and the socket the coordinator node listens on. By
default, they use every interface with IPv4 multicast. umbra uses only
IPv4. The coordinator node also listens on the loopback, for the render nodes
of its own machine.

```sh
umbra render scene.usda --cluster=studio --interface=eth1
umbra join --cluster=studio --interface=eth1
```

The coordinator node listens for its render nodes on a TCP port the system
chooses, and announces that port. `--port=<port>`, on `umbra render` with
`--cluster`, names the port instead, for a firewall to open. The port is
from 1 to 65535. A port already in use fails the run. Render nodes find the
port by mDNS, so `umbra join` takes no `--port`.

```sh
umbra render scene.usda --cluster=studio --port=7300
```

Multicast does not cross a container's own network. So umbra in a container
takes part in a cluster only on the host's network, with `--network host`.
umbra names a render node after its host name. A container has a name of
its own, the start of its ID, unless it shares the host's, with `--uts host`:

```sh
podman run --rm --network host --uts host --userns=keep-id:uid=65532,gid=65532 \
  -v "$PWD:/work:z" ghcr.io/sergioffpc/umbra:latest join --cluster=studio
```

Any program that browses DNS-SD sees the coordinator nodes on the network.
One example is `avahi-browse -r _umbra._tcp`. It shows each coordinator
node's build in its TXT record, as `version=` and `commit=`. umbra needs no
daemon of its own. It shares the mDNS port with `avahi-daemon` when one runs.
The announcement is not authenticated. Any machine can see it, or announce
the cluster's name first.

At the end of every run, on one machine or a cluster, the coordinator node
prints the cluster map. It follows the last frame's summary. The map says
which render nodes, and which devices inside each, rendered most of the run's
passes. It also says which are fastest.

```text
Cluster map: 4,096 passes on 2 render nodes
  render node 1 (render-01), 2 devices
    passes: 3,072 (75%), 102.4 passes/s
    per frame: sync 2.31 s, commit 312 ms
    peak RSS: 9.77 GiB, 3.21 GiB at most on a device
    waiting: 1.20 s (2%)
    cpu0 (cpu): 1,024 passes (25%), 34.1 passes/s, waiting 1.20 s (4%)
    cpu1 (cpu): 2,048 passes (50%), 68.3 passes/s, waiting 0 ms (0%)
  render node 2 (render-02), 1 device, lost
    passes: 1,024 (25%), 34.1 passes/s
    per frame: sync 2.12 s, commit 305 ms
    peak RSS: 9.58 GiB, 3.05 GiB at most on a device
    waiting: 2.40 s (8%)
    a device sat out: frame 1003
    cpu1 (cpu): 1,024 passes (25%), 34.1 passes/s, waiting 2.40 s (8%)
```

Each render node's heading names the render node and its devices. It says
whether the render node was lost. Under the heading, one line each gives:

- `passes`: its passes, their percentage of the run's, and its rate. The
  rate is in passes per second of the time it took part in the run.
- `per frame`: its mean sync and commit per frame.
- `peak RSS`: its peak memory, and the most memory one of its devices held.
  On a GPU, it depends on OptiX's cache of compiled programs. With an empty
  cache, the driver compiles umbra's GPU programs inside the render node.
  That raises the peak by hundreds of MiB, whatever the scene. Compare peaks
  of runs that found the cache filled. The cache is the directory that
  `OPTIX_CACHE_PATH` names, `/var/tmp/OptixCache_<user>` by default. A
  container that does not keep it compiles the programs on every run.
- `waiting`: its devices' time waiting for work.
- `a device sat out`: the frames in which one of its devices sat out. A
  device sits out a frame when it runs out of memory at a commit. It then
  sits out every later frame.

A frame that every device of every render node sits out fails the run. None
of them would render it. The error names the frame.

Then each device's row gives its passes and their percentage of the run's.
It gives the device's rate, and its time waiting for work. The time waiting
is in seconds and as a percentage of the device's time in the run.

The render nodes' percentages add up to 100%. Each render node's devices'
percentages add up to the render node's own. A lost render node keeps the
passes of the partial films it sent before. Its devices split them as the
figures it sent of the earlier frames say. Much waiting means the passes
came too few, or too slowly, to keep the device busy.

## Exit status

| Status | Meaning |
| --- | --- |
| 0 | Success. |
| 1 | Failure: umbra gave up, and said why on stderr as `fatal:`. |
| 2 | Usage error. It is one of: an unknown command or option; a bad value; a `--render-settings` name that no RenderSettings prim has, or that several have; a stage and command line that name no render settings; a bad `UMBRA_LOG`; `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY` other than 1 (see [The environment umbra needs](#the-environment-umbra-needs)); a run directory that holds files and no checkpoint (see [Where a render writes](#where-a-render-writes)); a checkpoint of a run that changed or cannot be read (see [Resuming a render](#resuming-a-render)); several frames into a product without a frame token; frames or a movie that `umbra encode` refuses (see [Making a movie](#making-a-movie)). |
| 75 | A run suspended by SIGTERM or SIGTSTP. Its frame in progress is in its checkpoint. |
| 130 | A run cancelled by SIGINT, confirmed by a second SIGINT within 5 seconds. |
| 128 + signal | umbra crashed, and wrote a crash report on stderr (see [When umbra crashes](diagnostics.md#when-umbra-crashes)). As 131, umbra was ended by SIGQUIT (Ctrl-\\), after it wrote its threads' stacks (see [Where umbra is working](diagnostics.md#where-umbra-is-working)). |

