# umbra

How to use the `umbra` command, task by task. How to install it is in the
repository's [README](../../README.md#install); how to read its messages,
its stats report, its hints and its crash reports is in
[diagnostics.md](diagnostics.md); how to render a job across many machines
is in [penumbra's](../penumbra/README.md).

`umbra help` lists the commands, and `umbra help <command>` every option of
one. The sections below show the options each task needs.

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
- [Watching a render](#watching-a-render)
- [Suspending and cancelling a render](#suspending-and-cancelling-a-render)
- [Resuming a render](#resuming-a-render)
- [Running umbra on a farm](#running-umbra-on-a-farm)
- [Clusters](#clusters)
- [Exit status](#exit-status)

## The environment umbra needs

umbra needs `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1` in its environment.
With it, OpenUSD names a stage's native instance prototypes the same way in
every process, so that the render nodes of a cluster, which each open the
stage, agree on the prims inside them. OpenUSD reads the variable as its
libraries load, before umbra runs any code, so umbra cannot set it for
itself: `umbra devices`, `render`, `join` and `encode` stop with a usage
error (exit status 2) when it is unset or holds anything but 1. The release
image and the devcontainer set it; elsewhere, set it once in the shell:

```sh
export USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1
export TF_ENV_SETTING_ALERTS_ENABLED=0
```

The second is optional: it silences the three lines OpenUSD prints at every
start for a setting the environment overrides, the first included. The
release image sets it too.

## Completing commands in bash

bash completes umbra's commands, their options and the values of an option
or argument from a fixed set, scenes (`.usd`, `.usda`, `.usdc` and `.usdz`
files) for a scene and directories for a directory, once it has sourced the
script `umbra completion bash` prints. To enable it in the current shell:

```sh
source <(umbra completion bash)
```

Add that line to `~/.bashrc` to enable it in every shell, or install the
script where bash-completion finds it:

```sh
umbra completion bash > ~/.local/share/bash-completion/completions/umbra
```

The release image carries the script as
`/usr/share/bash-completion/completions/umbra`, for an image built on it
that has a shell, and the devcontainer enables it for the umbra it builds.

## Rendering a scene

```sh
umbra render scene.usda
```

A render writes its render products into its run directory, named as the
stage's render settings say (see [Preparing a scene](#preparing-a-scene)),
and shows on stderr the devices it renders on and the progress of each phase.
The repository's reference scene, the Cornell box, renders a 512×512 image
with its color, albedo, normal, depth and denoised color into
`renders/cornell_box/final/default/cornell_box.exr`:

```sh
umbra render examples/cornell_box.usda
```

`--settings=<prim>` renders with another RenderSettings prim than the one
the stage names.

## Preparing a scene

A stage, and every layer it sublayers, references or payloads, is a USD
file (`.usd`, `.usda`, `.usdc` or `.usdz`) or an Alembic file (`.abc`),
whose transforms, geometry and cameras OpenUSD reads as prims, animated
over the archive's time samples at 24 time codes per second. Umbra reads
Alembic's Ogawa archives, its format since Alembic 1.5, not the legacy HDF5
ones. An Alembic file holds no render settings, so a stage that is one
opens but does not render: reference or sublayer it from a `.usda` that
authors them.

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

Umbra renders a stage through its `UsdRender` settings:

- **Render settings**: the prim given with `--settings`, or else the one the
  stage's `renderSettingsPrimPath` names. They must name a camera.
  `disableMotionBlur` and `disableDepthOfField` are honored.
- **Render products**: each is written as the OpenEXR file its
  `productName` names (`.exr` only), relative to the run directory (see
  [Where a render writes](#where-a-render-writes))
  unless absolute, its directories created. `$F`, `$F4` and `$FF` in the
  name expand to the frame, whole, zero-padded to 4 digits, or exact.
  Settings with no product render one, `<scene>.<frame>.exr` (`<scene>.exr`
  at the default time), with its color.
- **Render vars**: the raw sources `color`, `albedo`, `normal`, `depth` and
  `denoised`, the source name defaulting to the var's name. Channels are
  half, or float when the var's `dataType` is a float type. `lpe` and
  `primvar` vars are written as 0, with a warning, and a `primvar` var has
  as many channels as its `dataType` has components; one whose `dataType`
  has more than 4 components (`matrix3d`, `matrix4d`, `frame4d`) is left
  out, as are other vars, with a warning.
- **`umbra:samplesPerPixel`**: the samples per pixel, on the render product
  or else the render settings; 64 by default.
- **`umbra:dicingRate`**: on the render settings, the longest a triangle's
  edge of a subdivision surface may look from the camera, in pixels; 1 by
  default.

What umbra renders:

- **Meshes**, subdivision surfaces included (Catmull-Clark, Loop and
  bilinear), with their holes and numeric primvars, skinned by UsdSkel, and
  instanced natively or by point instancers. Implicit surfaces (sphere,
  cube, cylinder, cone, capsule, plane) render as meshes. Curves, points and
  volumes are left out, with a warning.
- **Light**: direct light, from a light to a surface and on to the camera. No
  light bounces between surfaces.
- **Lights**: UsdLux sphere, rect, disk and cylinder lights, with their
  intensity, exposure, color, color temperature, cone, and `normalize`. The
  light of an IES profile is spread evenly over the light's directions, and a
  rect light's texture is left out, each with a warning. Distant and dome
  lights, emissive meshes (MeshLightAPI) and lights without an area light
  nothing, with a warning. Light filters, light
  linking, shadow controls, `diffuse` and `specular`, `shaping:focus`,
  `shaping:cone:softness` and `shaping:ies:angleScale` are ignored, with a
  warning.
- **Materials**: every surface is matte, in its material's base color: the
  diffuse color of a UsdPreviewSurface, or the base color of a MaterialX
  standard, OpenPBR or glTF surface. A base color that is textured or read from
  a primvar renders as 18% gray. So does a mesh without a material, and a
  material that umbra cannot translate, the latter with a warning.
- **Cameras**: perspective and orthographic, with their lens (focal length,
  aperture, f-stop and focus distance), physical exposure and shutter; prims
  that move within the shutter are sampled over it.
- **Frames**: `--frames` and `--step` choose the time codes; by default, the
  stage's start to end time codes. Each frame has noise of its own, drawn by
  its place among the run's frames, so that two runs over different frames
  may give the same time code different noise.

## Where a render writes

Every render writes into a run directory of its own,
`<root>/<scene>/<settings>/<frames>/`:

- `<root>` is `renders/`, in the directory umbra runs in, or the directory
  `--root=<dir>` names.
- `<scene>` is the scene file's name without its extension: `shot010` for
  `shot010.usda`.
- `<settings>` is the name of the RenderSettings prim the render uses:
  `final` for `/Render/final`.
- `<frames>` is the frames it renders: the first and last time codes of
  `--frames`, or of the stage without it, and `x<step>` after them when
  `--step` is not 1: `1-24`, `1-24x2`. A stage with neither renders its
  default time alone, into `default`.

So a preview and a final render of one scene sit side by side, and so do
the tasks of a render farm that each render frames of their own under one
`--root` on a shared disk: each has its own run directory, checkpoint and
report, and none refuses or deletes another's. In a run directory, each
render product is written where its `productName` says, relative to it,
the render writes one `stats.<frame>.json` per frame (see
[Reporting a render's figures](diagnostics.md#reporting-a-renders-figures)), and the
render keeps its `checkpoint` while it runs (see
[Suspending and cancelling a render](#suspending-and-cancelling-a-render)).
`umbra encode` writes each product's movie beside the run directories, in
`<root>/<scene>/<settings>/` (see [Making a movie](#making-a-movie)). A
product whose `productName` is an absolute path is written there, outside
the run directory.

```sh
umbra render shot010.usda --settings=/Render/final   # into renders/shot010/final/<start>-<end>/ of the stage
umbra render shot010.usda --frames=1..24             # into renders/shot010/<settings>/1-24/
umbra render shot010.usda --frames=25..48 --step=2   # into renders/shot010/<settings>/25-48x2/
umbra render shot010.usda --root=/mnt/renders        # into /mnt/renders/shot010/<settings>/<frames>/
```

What the run directory holds decides what a render does, and no option
changes it. Missing or empty, the render starts from its first frame.
Holding a `checkpoint`, the render resumes from it (see
[Resuming a render](#resuming-a-render)). Holding anything else, the
frames and stats of a render that completed or was cancelled, those of a
render that crashed before its first checkpoint, or files you put there,
umbra refuses before it renders anything, with a usage error that names
the run directory and says to remove it to render again: umbra never
deletes a file of yours, nor a frame it cannot tell is finished. On a
cluster, only the coordinator writes files.

## Choosing the devices

```sh
umbra devices                                  # the devices umbra can render on
umbra render scene.usda --devices=cpu0,cpu1    # render on these only
```

A device is a CPU NUMA node (`cpu0`, `cpu1`, …) or an NVIDIA GPU (`gpu0`,
`gpu1`, …). `umbra devices` lists every NUMA node and every GPU, and says
which GPUs umbra can use. By default a render uses every NUMA node, and they
share each frame's work.

A render uses no GPU. CPU devices compute the light of the scene, and GPU
devices compute none, so a frame that both shared would mix two images. A
render without `--devices` warns that it leaves the GPUs out. A render that
names one, such as `--devices=gpu0`, is refused with a usage error.

`umbra render` renders as two processes: a coordinator, which reads the
render settings, hands out each frame's samples, gathers what was rendered,
denoises and writes the images, and a render node, which it starts itself
and which opens the scene and renders on the devices `--devices` names. The
two talk over TCP on the machine's loopback, as the render nodes of a
cluster talk over the network (see [Clusters](#clusters)), and share no
memory.

## Rendering a range of frames

```sh
umbra render scene.usda --frames=1..24             # time codes 1 to 24, both included
umbra render scene.usda --frames=12                # one frame
umbra render scene.usda --frames=1..24 --step=2    # every other time code
```

By default, a render covers the stage's start to end time codes. Put `$F4`
in a product's name to write each frame to its own file. A render of several
frames needs a frame token in every product's name, or each frame would
write over the last: without one, umbra refuses with a usage error before
anything renders. A render of one frame may name its product without one.

Each file of a frame holds two OpenEXR attributes that place it in its
sequence: `frame`, its time code, and `framesPerSecond`, the stage's
`timeCodesPerSecond` (24 when the stage authors neither it nor
`framesPerSecond`) as an exact fraction. An integer rate is `24/1`. A rate
within 0.002 of an NTSC rate, written as a rounded decimal, is that rate's
exact fraction (23.976 is `24000/1001`, 29.97 is `30000/1001`, and so are
59.94, 47.952 and 119.88). Any other rate is the closest fraction with a
denominator of at most 1000, exact for up to three decimals (12.5 is
`25/2`). A render whose rate has no such fraction (0, negative, below
1/2000 or above a million) warns, and its files carry `frame` alone.

```sh
oiiotool --info -v renders/scene/final/1-24/frame.0001.exr    # shows frame and framesPerSecond
```

Every file also holds OpenEXR's `chromaticities`, which say that its colors
are ACEScg: the primaries AP1 and the white of ACES. A viewer that reads
them shows the colors right without being told.

## Checking a render without rendering it

```sh
umbra render shot010.usda --frames=1..5 --step=2 --root=/mnt/renders --dry-run
```

`--dry-run` takes every option of `umbra render` and checks the render
without rendering it: it opens the stage and its render settings without
loading payloads, so it is quick, and makes every check a render makes
before it renders, such as the settings being there and every product of a
render of several frames having a frame token. It writes nothing and
creates no directory, and it does not look at the run directory, nor at
`--devices`, which are the business of the machine that renders. It exits
with 0 when the render would start, and 2, with the message the render
would give, when it would not. On stdout, it prints one line of JSON with
what it resolved:

```json
{"schema":1,"scene":"shot010","settings":"final","directory":"/mnt/renders/shot010/final","frames":[1.0,3.0,5.0]}
```

`schema` is the version of these fields, 1, which changes as the stats
file's does (see
[Reporting a render's figures](diagnostics.md#reporting-a-renders-figures)). `directory`
is `<root>/<scene>/<settings>`, absolute, the parent of the run directories
(see [Where a render writes](#where-a-render-writes));
`frames` are the time codes the render would render, after `--step`, the
stage's range without `--frames`, and `[null]` for a stage that renders its
default time alone. A render farm checks a job this way before it queues it.

## Making a movie

```sh
umbra render shot010.usda --frames=1..120      # renders/shot010/<settings>/1-120/beauty.0001.exr, ...
umbra render shot010.usda --frames=121..240    # renders/shot010/<settings>/121-240/beauty.0121.exr, ...
umbra encode shot010.usda                      # renders/shot010/<settings>/beauty.mp4, of frames 1 to 240
```

`umbra encode` turns the frames of completed runs into one movie per render
product, to play in any player or browser: HDR10 AV1 video in an MP4 file. It
takes the scene and the options of the runs it encodes, `--settings=<prim>`
and `--root=<dir>`, and finds their directory, `<root>/<scene>/<settings>/`,
as `umbra render` does. Every run directory there named after frames, as
`umbra render` names one, is joined: the frames of a render farm's tasks,
each rendered into a run directory of its own, make one movie. It reads only
the stage's render settings, without loading its payloads, so the scene must
still be there. For each product whose `productName` has a frame token, it
gathers the product's frames from every run directory and writes the movie
beside the run directories, named after the product's file name without its
frame token and extension: `beauty.$F4.exr` makes `beauty.mp4`. A product
without a frame token holds one image, which makes no movie: it is left out
with a warning. Settings without products render `<scene>.<frame>.exr`,
whose movie is `<scene>.mp4`.

Before it encodes anything, `umbra encode` fails with a usage error (exit
status 2) when:

- there is no run directory of frames;
- a run directory holds a `checkpoint`: its run has not completed, since
  it is suspended, failed or still rendering;
- a product with a frame token has no frames, as after a rename in the
  scene;
- two run directories hold the same frame of a product, as when a range
  was rendered again with other frames (`1-120/` beside `1-240/`): the
  error lists the frames and the directories of each, and umbra never
  picks one; delete the run directory that does not belong;
- a frame lacks `frame` or `framesPerSecond`, the frames disagree on their
  rate, display window or pixel aspect ratio, the display window's width or
  height is odd, or frames are missing between the first and the last, which
  the error lists with the run directories it searched;
- a movie it would write exists: umbra never replaces one, and the error
  names each movie there and says to remove it to encode it again.

The movie plays at `framesPerSecond` over the time codes between two
frames: frames rendered with `--step=2` from a stage of 24 time codes per
second play at 12 frames per second, so the movie lasts as long as the
animation. There is no option for the rate. Each picture is the frames'
display window, black where the data window does not reach, with their pixel
aspect ratio. It shows the layer of the product's denoised color var, whose
`sourceName` is `denoised`, whatever its prim is named; without one, its
color var; or the layer `--layer=<name>` names.

The colors go through OpenColorIO's display `Rec.2100-PQ - Display` and its
view `ACES 2.0 - HDR 1000 nits (P3 D65)`, from the config `$OCIO` names or
OpenColorIO's built-in CG config: the view maps the scene's light to at most
1000 cd/m² in the P3-D65 gamut, and the display encodes it with PQ. The movie
is 10-bit Y′CbCr 4:2:0 with BT.2020's matrix, in limited range, flagged as
BT.2020 primaries and PQ, with the view's mastering display (P3-D65, 0.0001
to 1000 cd/m²) and the MaxCLL and MaxFALL measured over its pictures, so a
first pass reads every frame before the second encodes it. An HDR screen
shows its highlights; on an SDR screen, the player tone-maps it.

libaom encodes at a constant quality, `cq-level` 20, with `cpu-used` 6,
rows in parallel, on every hardware thread. The values are fixed: they keep
a render's noise and gradients free of visible artifacts. The movie is
written into its name with `.tmp` appended and renamed when complete, so a
failed encode leaves nothing behind. The progress of both passes and a
summary line, with the rate, the size, MaxCLL and MaxFALL, go to stderr.

## Watching a render

Umbra can show its frames in [tev](https://github.com/Tom94/tev) as they
render, the whole image from the first samples on, its noise clearing as
more samples come in. Start tev first, then render with `--display=tev`:

```sh
tev </dev/null &                                       # listens on 127.0.0.1:14158
umbra render examples/cornell_box.usda --display=tev
```

tev reads image paths from its standard input, so a tev started in the
background of an interactive shell stops as soon as it reads from the
terminal (`Stopped (tty input)`). The `</dev/null` gives it an empty input
instead.

Each render product of each frame opens as an image in tev, named after its
file and with the channels of its OpenEXR file, one layer per render var
(`color`, `albedo`, `normal`, …). It shows the whole image each time the
coordinator gathers what a render node rendered, the mean of the samples
gathered so far, until every sample is in: about once a second on one
machine, and on a cluster as often as the render nodes send theirs, which
the coordinator chooses (see [Clusters](#clusters)). A denoised var shows
black until the frame is written. The OpenEXR files are written as usual.

A tev that listens elsewhere is named by a URL, `--display=tev://<host>` or
`--display=tev://<host>:<port>`, the port 14158 when it is left out. An
IPv6 host goes in brackets, as in any URL: `--display=tev://[::1]` or
`--display=tev://[::1]:9000`. Start tev with that address:

```sh
tev --hostname=127.0.0.1:9000 </dev/null &
umbra render scene.usda --display=tev://127.0.0.1:9000
```

If umbra cannot reach tev, or tev stops answering for a second, umbra warns
once and keeps rendering without showing the frames.

## Suspending and cancelling a render

A render is running from its first frame until it completes, is suspended,
is cancelled or fails. Each signal has one meaning while it runs:

| Signal | The render is | What happens | Exit status |
| --- | --- | --- | --- |
| SIGTERM, SIGTSTP (Ctrl-Z) | suspended | The coordinator hands out no more samples and asks every render node to stop: each finishes the batch of samples its devices render and sends what it rendered, and the frame in progress is written to the checkpoint. Then a line says the render is suspended, and that running the same command again resumes it: umbra has exited, so there is no `fg`. | 75 |
| A first SIGINT (Ctrl-C) | still running | Nothing is cancelled. For 5 seconds, the progress line ends with a countdown, `\| Ctrl-C again within 3 s to cancel`; when stderr is not a terminal, one log line says the same. After them, the progress line is as before, and a later Ctrl-C asks again. | |
| A second SIGINT (Ctrl-C) within 5 seconds | cancelled | Nothing of the frame in progress is written, and the checkpoint is deleted. | 130 |
| SIGINT, SIGTERM or SIGTSTP while it suspends or cancels | unchanged | Nothing: each says `already suspending; Ctrl-\ ends at once`, or `already cancelling; Ctrl-\ ends at once`. A Ctrl-C does not turn a suspend into a cancel. | |
| SIGQUIT (Ctrl-\\) | ended at once | umbra writes its threads' stacks and dies (see [Where umbra is working](diagnostics.md#where-umbra-is-working)), without waiting for the render nodes; the last periodic checkpoint stays. | 131 |

The coordinator alone acts on these signals: the render node `umbra
render` starts ignores them, though a terminal sends Ctrl-C and Ctrl-Z to
both. The frames written before the one in progress stay either way.
Frames render one after another, so one frame is in progress at a time,
from its start until every sample of it is rendered, and the frame before
it until it is written. A render that completes deletes its checkpoint;
one that fails keeps the last one it wrote. Until the run directory is
ready, a signal ends umbra as it does any program, with nothing written.

While it renders, umbra writes the frame in progress to `checkpoint` in the
run directory every 15 minutes, so that a crash loses at most that much of
it.

The checkpoint is one multipart OpenEXR file, without the `.exr` suffix so
that a glob of the run's images leaves it out. It holds one part per render
var of each product of the frame in progress, named `<product>/<var>` with
the product's index in the render settings (`0/color`), as float32 means of
the samples rendered so far, and one part per product of each pixel's
count of samples (`0/umbra:samples`). Each part's header says which:
`umbra:frame`, `umbra:product`, `umbra:file`, `umbra:var`,
`umbra:samplesPerPixel`, the samples per pixel of the product,
`umbra:passes`, those rendered, and `umbra:passRanges`, which ones, as
half-open ranges (`[0,36) [40,52)`). A part that holds light, such as
`color`'s, has `umbra:value` say `CIE XYZ`, the space its R, G and B
channels are then in. It also names the run, so that the
checkpoint is known to belong to it: `umbra:version`, `umbra:commit`,
`umbra:scene`, `umbra:settings` and `umbra:layers`, the SHA-1 of every
layer of the stage.

```sh
oiiotool --info -v renders/scene/final/1-24/checkpoint    # its parts and their headers
```

A checkpoint is written next to the last one and renamed over it once it is
on the disk, so a crash while it writes leaves the last one whole. The
coordinator writes it from the images it gathered, which lag the render by
at most a second on one machine; no render node waits for it. A
checkpoint that takes more than 5% of the interval is warned about: the run
directory's disk is slow for the size of the frame. The run directory holds
the checkpoint after a suspend or a failure, so the same command, run
again, resumes the render (see [Resuming a render](#resuming-a-render)).

On a cluster, the checkpoint holds what every render node has sent the
coordinator, at most a minute behind the render (see
[Clusters](#clusters)). A render node whose render suspends then looks for
the next coordinator, as at the end of any render.

## Resuming a render

A render whose run directory holds a checkpoint continues the render that
wrote it, after a suspend, a failure or a crash. Run the command that
started the render again, so that it finds the same run directory, whose
name follows from the frames:

```sh
umbra render scene.usda --settings=/Render/final   # suspended: exit 75
umbra render scene.usda --settings=/Render/final   # renders the rest
```

Before it renders, it says so, with the run directory, the frame it
resumes at, and how many of the passes of each of that frame's products
the checkpoint holds:

```text
Resuming the run in 'renders/scene/final/1-24' from its checkpoint, at frame 7, which holds 412 of the 1024 passes of renders/scene/final/1-24/beauty.0007.exr
```

A render that cannot write a frame, on a disk that is full or a mount that
is gone, fails as soon as that write fails, with the write's error, and
keeps the frame in its checkpoint: once the disk has room, the same command
resumes at that frame.

The resumed render skips the frames written before the checkpoint, starts
the frame in progress from the samples the checkpoint holds, renders only
those it does not hold, and goes on to the frames after it. Its images are
those of a render that never stopped, up to the rounding of the mean of
their samples. It writes the stats files of the frames it renders, and
replaces the file of the frame it resumes. The render nodes, their devices,
their number and the cluster may differ from the first render's. Each task
of a render farm resumes on its own, in its own run directory.

The checkpoint's samples are of the scene as it was, so umbra resumes only
the same render: it refuses, with a usage error that names what changed,
when umbra's version or commit, the scene's file, the render settings
prim, a layer of the stage (its SHA-1) or the frames (`--frames`,
`--step`) are not the checkpoint's. The scene's file may be named by
another path of the same file name: from another directory, by its
absolute path or through a symlinked directory; a file of the same name
elsewhere is another scene.
Nothing overrides that, and umbra keeps the checkpoint: the error says to
remove the run directory to render again.

## Running umbra on a farm

A job scheduler runs `umbra render` as it runs any batch job, and talks to
it through its signals and its exit status. umbra has no time limit of its
own: the scheduler decides how long a job may run, and ends it with
SIGTERM.

- **SIGTERM suspends.** umbra writes the frame in progress to the
  checkpoint and exits with 75 (see
  [Suspending and cancelling a render](#suspending-and-cancelling-a-render)).
  Running the same command again resumes it, on this machine or another
  that sees the same `--root` (see [Resuming a render](#resuming-a-render)).
- **Give it a grace period.** Between SIGTERM and SIGKILL, leave the
  render time to finish the batch of samples its devices are on, gather
  what its render nodes rendered and write the checkpoint; the line that
  starts with `Suspended:` says it is done. A render killed before then
  resumes from its last periodic checkpoint.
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
[its manual](../penumbra/README.md)). Without a
scheduler, `timeout` gives a render a budget the same way;
`--preserve-status` keeps umbra's exit status rather than its own 124:

```sh
timeout --preserve-status -s TERM -k 10m 8h umbra render scene.usda   # exit 75
umbra render scene.usda                                               # the rest
```

## Clusters

A cluster is one coordinator, the `umbra render` that reads the scene's
render settings and writes its images, and the render nodes that find it on
the network and render it: `umbra join` on other machines, beside the
render node `umbra render` starts on its own. Both name the cluster
with `--cluster=<name>`, which neither has by default, so a machine never
joins a cluster nobody chose for it. Several clusters can share a network.

```sh
umbra render scene.usda --cluster=studio    # the coordinator of 'studio'
umbra join --cluster=studio                 # a render node of 'studio'
```

Every render node opens the scene itself, by the path the coordinator
gives it: the scene and every file it reads must be at the same paths on
every machine, on a file system they share. Nothing of the scene crosses
the network, only the samples to render and the images rendered. A render
node whose scene is not the coordinator's, a layer that differs or another
`$OCIO` color configuration, is refused, saying what differs; one that
cannot open the scene leaves, saying why.

The coordinator announces its cluster on the local network by multicast DNS
as a DNS-SD service, `studio._umbra._tcp.local`, with the port it listens on
for its render nodes. Before it announces the name it asks the network
whether another machine has it, and if one does it refuses to start,
naming that machine:

```text
fatal: the cluster 'studio' has a coordinator already, on render-01 (192.168.1.7); stop it, or give this cluster another name
```

Stop that coordinator, or choose another name. Names are 1 to 63 bytes,
without a dot, and compare without regard to case: `Studio` is `studio`.
When the render ends, the coordinator withdraws its announcement.

A render node searches the network for the coordinator of its cluster,
joins it, and renders the coordinator's scene on its own devices until the
coordinator's render ends; then it frees what it held of the scene and
searches for the next coordinator, until it is stopped with Ctrl-C or
SIGTERM:

```text
Looking for the coordinator of cluster 'studio'
Found the coordinator of cluster 'studio': render-01 (192.168.1.7:41234)
Render node 2 (render-02) joined the run of /mnt/projects/shot010/shot010.usda
The run of render-01 (192.168.1.7:41234) ended
The coordinator of cluster 'studio' on render-01 (192.168.1.7:41234) withdrew its announcement
```

A render node renders on every CPU device of its machine, or on those
`--devices` names, as `umbra render` does:

```sh
umbra join --cluster=studio --devices=cpu0,cpu1
```

A render node may join at any time: it opens the scene, which may take
minutes while the others render on, then renders the frame in progress and
those after it. The coordinator says when each joins, with its devices:

```text
Render node 2 (render-02) joined, with 2 devices
```

Each render node asks the coordinator for samples as its devices need
them, and sends back what they rendered every film interval, which the
coordinator chooses for each render node as it goes: the shortest that
keeps the images of every render node within a tenth of the coordinator's
time, from one second to a minute. A render node starts at a second, and
the coordinator measures what each of its images costs it, from letting
it go to folding it into its own, receiving it over the network included:
with 4 render nodes whose images cost 0.3 s each, each sends one every
12 s; with images of a few milliseconds, as on one machine, every second.
A shorter interval keeps tev and the checkpoint closer behind the render.
Each frame's stats file reports each render node's, and a cluster whose
images would need more than a minute ends with the `film-interval` hint
(see [Hints at the end of a run](diagnostics.md#hints-at-the-end-of-a-run)). The
coordinator gathers each image from them, then denoises and writes it; the
images are those one machine renders, up to the rounding of the last bits
of a float. A render node started by hand on the coordinator's machine
connects to it over the loopback, as the one `umbra render` starts does.

With `--devices=none` the coordinator starts no render node of its own,
and renders with the render nodes that join it alone; without `--cluster`
none can, so that is an error:

```sh
umbra render scene.usda --cluster=studio --devices=none
```

The coordinator gives up on a render node that sends it nothing for 5 s,
whose connection closes, or that holds samples and sends nothing it
rendered for long, and the render goes on without it: the samples it held
go to the others, so the image still gets every sample, and none twice:

```text
warning: Lost render node 2 (render-02): its connection closed
```

A render node whose coordinator is gone gives up on the run, frees its
devices and searches again.

Without `--cluster`, a render that loses its last render node writes its
checkpoint and fails, to be resumed by running it again; with it, the
coordinator waits for another to join:

```text
Waiting for a render node to join
```

Ctrl-C or SIGTERM stops a render node that is rendering by leaving the
render cleanly: its devices finish the batch of samples each holds, it
sends the coordinator what it rendered, and the coordinator hands out the
rest again, so the image loses nothing. Then it exits. A second Ctrl-C or
SIGTERM, while it leaves, ends it at once. A render node whose device fails
leaves the same way, and the render goes on without it, with a warning that
names the render node, the device and the error.

Every machine of a cluster runs the same build of umbra: the same
version, built from the same commit, which `umbra version --build-options`
shows. Its machines render the passes of one image, and two builds may
compute a pass differently, so a coordinator and a render node of two
builds refuse each other when the render node connects, each naming both
builds. The render node then ignores that coordinator, with one warning,
until it says goodbye, its announcement expires or another takes its
place; the coordinator warns of each render node it refuses:

```text
warning: Ignoring render-01 (192.168.1.7:41234): cannot join the coordinator at 192.168.1.7:41234: the coordinator is umbra 0.4.0 built from 8bf805a4c1e2d3f4a5b6c7d8e9f0a1b2c3d4e5f6 and this one is umbra 0.4.0 built from b3b881c0d1e2f3a4b5c6d7e8f9a0b1c2d3e4f5a6; every machine of a cluster runs the same build of umbra
```

Give a cluster a token, so that only your machines join it. Every machine
of the cluster holds the same token, a secret of at least 16 printable
characters without spaces, such as one `openssl rand -hex 32` prints, in
`UMBRA_CLUSTER_TOKEN` or in a file named by `--cluster-token-file=<path>`
that only its owner can read (`chmod 600`); a file that others can read,
or both at once, is a usage error. The coordinator's own render node holds
its token too.

```sh
(umask 077 && openssl rand -hex 32 > "$HOME/.umbra-token")
umbra render scene.usda --cluster=studio --cluster-token-file="$HOME/.umbra-token"
umbra join --cluster=studio --cluster-token-file="$HOME/.umbra-token"
```

When a render node connects, it and the coordinator each prove they hold
the token without sending it: a render node without it, or with another,
is refused, and a render node never renders for a coordinator that cannot
prove it holds the token. Each says why, and the render node then ignores
that coordinator, as one of another build:

```text
warning: refused a connection from 192.168.1.9:51022: the render node's proof of the cluster token is wrong: it holds another token, or replayed an old answer
warning: Ignoring render-01 (192.168.1.7:41234): cannot join the coordinator at 192.168.1.7:41234: the coordinator refused this render node's cluster token: the two tokens differ
```

Without a token, a cluster is open to any machine on the network, and
both `umbra render --cluster` and `umbra join` warn of it when they
start:

```text
warning: Cluster 'studio' has no cluster token: any machine that reaches this coordinator can join it as a render node; set UMBRA_CLUSTER_TOKEN or --cluster-token-file on every machine of it, and keep it on a private network or VPN
```

The token proves who joins; it does not encrypt what the machines send
each other, the scene's path and the images, nor protect it from a peer
that can change the traffic in flight. Run a cluster on a private network,
or across a VPN such as WireGuard or Tailscale, on any network you do not
trust.

`--interface=<name>`, on either, limits the announcement, the search and
the socket the coordinator listens on to one network interface, for a
machine on several networks; by default they use every interface with
IPv4 multicast. Only IPv4 is used. The coordinator listens on the
loopback too, for the render nodes of its own machine.

```sh
umbra render scene.usda --cluster=studio --interface=eth1
umbra join --cluster=studio --interface=eth1
```

The coordinator listens for its render nodes on a TCP port the system
chooses, and announces it. `--port=<port>`, on `umbra render` with
`--cluster`, names that port instead, from 1 to 65535, for a firewall to
open; a port already in use fails the render. Render nodes find the port
by mDNS, so `umbra join` takes no `--port`.

```sh
umbra render scene.usda --cluster=studio --port=7300
```

Multicast does not cross a container's own network, so umbra in a container
takes part in a cluster only on the host's network, with `--network host`:

```sh
podman run --rm --network host --userns=keep-id:uid=65532,gid=65532 \
  -v "$PWD:/work:z" ghcr.io/sergioffpc/umbra:latest join --cluster=studio
```

Any program that browses DNS-SD sees the coordinators on the network, such
as `avahi-browse -r _umbra._tcp`, which shows each one's build in its TXT
record, `version=` and `commit=`; umbra needs no daemon of its own, and
shares the mDNS port with `avahi-daemon` when one runs. The announcement
is not authenticated: any machine can see it, or announce the cluster's
name first.

At the end of every render, on one machine or a cluster, after the last
frame's summary, the coordinator prints the cluster map: which render
nodes, and which devices inside each, rendered most of the render's passes,
and which are fastest.

```text
Cluster map: 4,096 passes on 2 render nodes
  render node 1 (render-01), 2 devices
    passes: 3,072 (75%), 102.4 passes/s
    per frame: sync 2.31 s, commit 312 ms
    peak RSS: 9.8 GiB, 3.2 GiB at most on a device
    waiting: 1.20 s (2%)
    cpu0 (cpu): 1,024 passes (25%), 34.1 passes/s, waiting 1.20 s (4%)
    cpu1 (cpu): 2,048 passes (50%), 68.3 passes/s, waiting 0 ms (0%)
  render node 2 (render-02), 1 device, lost
    passes: 1,024 (25%), 34.1 passes/s
    per frame: sync 2.12 s, commit 305 ms
    peak RSS: 9.6 GiB, 3.1 GiB at most on a device
    waiting: 2.40 s (8%)
    a device sat out: frame 1003
    cpu1 (cpu): 1,024 passes (25%), 34.1 passes/s, waiting 2.40 s (8%)
```

Each render node's heading names it, its devices and whether it was
lost; under it, a line each gives its passes and their percentage of the
render's, its rate, in passes per second of the time it took part in the
render, its mean sync and commit per frame, its peak memory and the most
memory one of its devices held, its devices' time waiting for work, the
frames in which one of its devices sat out, out of memory at a commit,
after which it sits out every frame. A frame that
every device of every render node sits out fails the render, naming the
frame, since none of them would render it. Then each device's row
gives its passes, their percentage of the render's, its rate, and its time waiting for work, in seconds and as a
percentage of its time in the render. The render nodes' percentages add up
to 100%, and each render node's devices' to its own. A render node lost
keeps the passes of the films it sent before; they are split between its
devices as the figures it sent of the frames before say. Much waiting means
the passes came too few, or too slowly, to keep the device busy.

## Exit status

| Status | Meaning |
| --- | --- |
| 0 | Success. |
| 1 | Failure: umbra gave up, and said why on stderr as `fatal:`. |
| 2 | Usage error: an unknown command or option, a bad value, a bad `UMBRA_LOG`, `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY` other than 1 (see [The environment umbra needs](#the-environment-umbra-needs)), a run directory that holds files and no checkpoint (see [Where a render writes](#where-a-render-writes)), a checkpoint of a render that changed or cannot be read (see [Resuming a render](#resuming-a-render)), several frames into a product without a frame token, or frames or a movie `umbra encode` refuses (see [Making a movie](#making-a-movie)). |
| 75 | A render suspended by SIGTERM or SIGTSTP, its frame in progress in its checkpoint. |
| 130 | A render cancelled by SIGINT, confirmed by a second within 5 seconds. |
| 128 + signal | umbra crashed, and wrote a crash report on stderr (see [When umbra crashes](diagnostics.md#when-umbra-crashes)); or, as 131, was ended by SIGQUIT (Ctrl-\\), after writing its threads' stacks (see [Where umbra is working](diagnostics.md#where-umbra-is-working)). |

