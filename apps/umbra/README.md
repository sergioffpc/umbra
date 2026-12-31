# umbra

This manual shows how to use the `umbra` command, task by task. Other
documents cover the rest:

- how to install umbra: the repository's [README](../../README.md#install);
- how to read its messages, its stats report, its hints and its crash
  reports: [diagnostics.md](diagnostics.md);
- how to render a job across many machines:
  [penumbra's manual](../penumbra/README.md).

`umbra help` lists the commands. `umbra help <command>` lists every option of
one command. The sections below show the options each task needs. If you are
new to rendering, read [The words of this manual](#the-words-of-this-manual)
first.

## Contents

- [The words of this manual](#the-words-of-this-manual)
- [The environment umbra needs](#the-environment-umbra-needs)
- [Completing commands in bash](#completing-commands-in-bash)
- [Rendering a scene](#rendering-a-scene)
- [Preparing a scene](#preparing-a-scene)
- [Where a render writes](#where-a-render-writes)
- [Choosing the devices](#choosing-the-devices)
- [Path guiding](#path-guiding)
- [Rendering a range of frames](#rendering-a-range-of-frames)
- [Reviewing a sequence before it is finished](#reviewing-a-sequence-before-it-is-finished)
- [Rendering a part of the image](#rendering-a-part-of-the-image)
- [Checking a render without rendering it](#checking-a-render-without-rendering-it)
- [Checking that a frame fits the devices](#checking-that-a-frame-fits-the-devices)
- [Denoising the frames](#denoising-the-frames)
- [Making a movie](#making-a-movie)
- [Reading a run's figures](#reading-a-runs-figures)
- [Watching a render](#watching-a-render)
- [Suspending and cancelling a render](#suspending-and-cancelling-a-render)
- [Resuming a render](#resuming-a-render)
- [Running umbra on a farm](#running-umbra-on-a-farm)
- [Clusters](#clusters)
- [Exit status](#exit-status)

## The words of this manual

umbra makes images from a description of a 3D scene. These words name the
scene:

- **Scene**: the file you give to umbra. OpenUSD, or USD for short, is the
  format of the file and the library that reads it.
- **Layer** and **stage**: a scene file may bring in other files. Each file is
  a layer. All of them together, as umbra reads them, are the stage. A
  **payload** is a part of the stage that a program may leave unread, to
  open a large scene quickly.
- **Prim**: one object of the stage, such as a mesh, a light or a camera. A
  path names it, such as `/Render/final`.
- **Time code**: a moment on the stage's timeline. The stage says how many
  time codes make a second, such as 24. A stage without animation has only
  the **default time**.
- **Render settings**: the prim that says what to render: the camera, the
  size of the image, and the images to write.

These words name what umbra makes:

- **Frame**: the images of one time code. **Run**: one `umbra render`, with
  all its frames. A run that stops and is resumed is still one run.
- **Render product**: one image file that a frame writes. **Render var**: one
  quantity that the file holds for each pixel, such as the color, or the
  distance to what the pixel shows. Each number of a var is a **channel**. A
  color has a channel for red, one for green and one for blue.
- **Sample**: umbra finds the light of a pixel by following random paths of
  light. One path is one sample. The pixel is the mean of its samples. With
  few samples, the image shows **noise**, a grain that fades as samples are
  added. `spp` stands for samples per pixel.
- **Sample pass**: one sample of every pixel of the image. With 256 samples
  per pixel, a product takes 256 passes. umbra shares out the work in
  passes.

And these name what does the work:

- **Device**: a processor umbra renders on: a CPU, or a GPU.
- **Render node**: a process of umbra that renders, on the devices of its
  machine.
- **Coordinator node**: the process of umbra that directs a run. It shares
  out the passes among the render nodes, and writes the images. Both run
  on your machine when you type `umbra render`.

## The environment umbra needs

umbra needs `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1` in its environment.
A scene may place one object many times, such as a tree in a forest. OpenUSD
then keeps one copy of the object, called a prototype, and gives it a name.
With the variable, OpenUSD gives it the same name in every process. Several
machines may render one scene together, and each opens the scene itself (see
[Clusters](#clusters)). So they all have to use the same names.

OpenUSD reads the variable as it loads, before umbra runs any code. So
umbra cannot set the variable for itself. `umbra devices`, `render`,
`join` and `encode` stop with a usage error (exit status 2) when it is unset
or holds anything but 1. The release image and the devcontainer set it.
Elsewhere, set it once in the shell:

```sh
export USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1
export TF_ENV_SETTING_ALERTS_ENABLED=0
```

The second variable is optional. OpenUSD prints three lines at every start
for each setting of its own that the environment changes, the first variable
included. The second variable silences them. The release image sets it too.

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

A run writes its images, the render products, into a directory of its own,
the run directory. The render settings of the scene name each product (see
[Preparing a scene](#preparing-a-scene)).

On stderr, the run shows the devices it renders on, and the progress of each
phase, such as the render of a product. On a terminal, more lines show under
the phase's line. They say what the machine is busy with, so that you see
what slows the render:

- `cpu` and `ram`: how busy umbra keeps the CPUs it may use, how often a
  limit stopped it, how long it waited for a CPU, and how much memory it
  holds;
- `gpu` and `vram`, on a machine with GPU devices: how busy the GPUs are, how
  long heat or their power limit slowed them, the share that other processes
  took, and the GPU memory in use;
- `disk` and `network`: the bytes per second that come in (↓) and go out
  (↑), and the share of the last second spent waiting on each,
  `N% blocked`.

```text
Rendering output/cornell_box/final/default/cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.33 s
  cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
  gpu 88% busy, 9% throttled, 15% others · vram 80%
  disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s ↑4.0 MB/s, 60% blocked
```

The `disk` and `network` rates are the whole machine's, not umbra's alone. So
a disk that another process keeps busy shows too. These sections say what
each figure means: [the CPU and the
memory](diagnostics.md#the-cpu-and-memory-under-a-phase), [the
GPUs](diagnostics.md#the-gpus-under-a-phase), and [the disk and the
network](diagnostics.md#the-machines-io-under-a-phase).

While a product renders, a line for each device of the run follows. It gives
the share of the last second that the device waited for passes to render, its
memory in use, and why it is slowed down, if it is. `umbra render` shows the
devices of every render node, those of other machines included:

```text
  render-01 gpu1   3% waiting, vram 62%, throttled: thermal
  render-02 gpu0  48% waiting, vram 29%
```

[The render devices under a render
phase](diagnostics.md#the-render-devices-under-a-render-phase) says what
each figure means.

A figure that holds the render back is drawn in reverse video: the colors of
its text and of its background are swapped. The eye then finds it without
reading every line. A share of waiting, stops or slowdown over the last
second is marked from 25% on. So is a device's `throttled: <reason>`. Here
`[...]` stands for the reverse video:

```text
  cpu 94% busy, 12% throttled, [31% pressure] · ram 68%, 3% stalled
  render-01 cpu1   3% waiting, ram 62%, [throttled: thermal]
```

[The bottleneck's mark](diagnostics.md#the-bottlenecks-mark) says when a
figure is marked.

The repository holds a scene to try, the Cornell box: a small room with one
lamp. It renders a 512×512 image into
`output/cornell_box/final/default/cornell_box.exr`. The image holds four
render vars: the color, the albedo, the normal and the depth.
[Preparing a scene](#preparing-a-scene) says what they are. `umbra denoise`
then takes the noise out of the color (see
[Denoising the frames](#denoising-the-frames)):

```sh
umbra render examples/cornell_box.usda
umbra denoise examples/cornell_box.usda
```

A scene may hold several render settings, such as `preview` and `final`. The
stage names the ones to use. `--render-settings=<name>` uses others. It takes
the name of a RenderSettings prim: `final` for `def RenderSettings "final"`.

## Preparing a scene

A scene, and every layer it brings in, is one of two kinds of file:

- a USD file: `.usd`, `.usda`, `.usdc` or `.usdz`;
- an Alembic file: `.abc`, a format in which programs exchange animated
  geometry.

OpenUSD reads the transforms, the geometry and the cameras of an Alembic file
as prims. Their animation takes 24 time codes per second. umbra reads
Alembic's Ogawa archives, its format since Alembic 1.5. It does not read the
older HDF5 archives.

An Alembic file holds no render settings. So umbra opens a scene that is an
Alembic file, and cannot render it. Bring it into a `.usda` file that holds
the render settings, as a reference or a sublayer:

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

The scene says what to render in prims of the types that OpenUSD's
`UsdRender` defines. umbra reads these:

- **Render settings**: a `RenderSettings` prim. By default, umbra takes the
  one that the stage's `renderSettingsPrimPath` names. With
  `--render-settings=<name>`, umbra looks for a RenderSettings prim of that
  name anywhere in the stage, outside its payloads. To use settings that lie
  in a payload, name them in `renderSettingsPrimPath`. One prim alone must
  have the name. If none has it, umbra refuses it and lists the names it
  found. If several have it, umbra refuses it and lists their paths. The
  settings must name a camera. umbra honors `disableMotionBlur` and
  `disableDepthOfField`.
- **Render products**: umbra writes each `RenderProduct` as an OpenEXR file,
  an image format that holds many channels and very bright values.
  `productName` names the file, and must end in `.exr`. A relative name is
  relative to the run directory (see
  [Where a render writes](#where-a-render-writes)). umbra creates the
  directories in it. Settings with no product render one product with its
  color. That product is `<scene>.<frame>.exr`, or `<scene>.exr` at the
  default time.
- **Frame tokens**: a token in `productName` stands for the frame's time
  code. At time code 12.5:

  | Token | Becomes | Example |
  | --- | --- | --- |
  | `$F` | the whole part | `12` |
  | `$F4` | the whole part, with zeros in front to 4 characters | `0012` |
  | `$FF` | the exact time code | `12.5` |

  `$FF` writes every digit, and never an exponent: frame 100000 becomes
  `100000`, and time code 0.00005 becomes `0.00005`.

  A negative time code keeps its sign, which is one of the 4 characters of
  `$F4`. At -0.5, `$F4` becomes `-000`.

  With a `--step` that is not a whole number, use `$FF`. Frames 1 and 1.5
  both have the name `0001` with `$F4`, and the later one would replace the
  earlier. umbra refuses such a run before anything renders.
- **Render vars**: umbra renders the `RenderVar` prims whose `sourceType` is
  `raw` and whose `sourceName` is one of these. Without a `sourceName`, the
  prim's own name counts:

  | Var | Holds, for each pixel |
  | --- | --- |
  | `color` | the light that reaches the camera |
  | `albedo` | the share of the light that the surface sends back, for red, green and blue: its own color, without the lighting |
  | `normal` | the direction the surface faces |
  | `depth` | the distance to the surface, in meters |
  | `guiding` | the direction from which path guiding expects the most light to reach the surface (see [Path guiding](#path-guiding)) |

  A channel is a 16-bit float, or a 32-bit one when the var's `dataType` is a
  float type. umbra writes a var of the types `lpe` and `primvar` as 0, with
  a warning. A `primvar` var has as many channels as its `dataType` has
  components. With more than 4 components (`matrix3d`, `matrix4d`,
  `frame4d`), umbra leaves it out, with a warning. It leaves out every other
  var with a warning too.

  A run never takes the noise out of an image. `umbra denoise` does, later,
  from the color, the albedo and the normal of each frame (see
  [Denoising the frames](#denoising-the-frames)). So a run that starts warns
  once of each product that has `color` and lacks `albedo` or `normal`, since
  `umbra denoise` cannot denoise it. The run goes on.

  A var's name may not start with `umbra` and an uppercase letter, as in
  `umbraDenoise`. umbra keeps such names for the layers that it adds to a
  frame's file, and a run that meets one fails as it starts. `umbrella` is a
  name like any other.
- **`umbra:samplesPerPixel`**: the samples per pixel. More samples give less
  noise and take longer. umbra reads it on the render product, or else on the
  render settings. The default is 64.
- **`umbra:dicingRate`**: how finely umbra cuts smooth surfaces into
  triangles. It is the longest that a triangle's edge may look from the
  camera, in pixels. umbra reads it on the render settings. The default is
  1.
- **`umbra:pathGuiding`**: a `bool` that turns path guiding on or off.
  umbra reads it on the render settings. The default is off, on CPU and GPU
  devices alike: a stage is guided only when it authors
  `bool umbra:pathGuiding = true`. Any other type is an error that names the
  prim. A scene lit straight by its lights gains little from guiding, and a
  scene whose light comes in through a gap gains much. A guided stage needs
  the render node that `umbra render` forks on the coordinator node's machine
  (see [Path guiding](#path-guiding)).
- **`umbra:imageTileOrder`**: the order in which a CPU device renders the
  image. It cuts the image into squares of 16 × 16 pixels, the image tiles,
  and numbers them along a path. umbra reads it on the render settings, as a
  token or a string:

  | Value | The path | For |
  | --- | --- | --- |
  | `hilbert`, the default | a Hilbert curve, which goes from each image tile to one beside it | the fewest texture reads in most scenes |
  | `scanline` | row after row, from the top | a landscape, whose textures lie in bands |
  | `spiral` | from the middle outwards | seeing the middle of the image first |

  The image is the same with each order. Only the time changes. umbra refuses
  any other value before anything renders, and names the prim and the three
  values.

What umbra renders:

- **Meshes**: meshes of polygons, with their holes. A subdivision surface, a
  mesh that stands for a smooth surface, renders smooth (Catmull-Clark, Loop
  and bilinear). A skeleton may bend a mesh (UsdSkel). A mesh may be placed
  many times, by native instances or by point instancers. The basic shapes
  (sphere, cube, cylinder, cone, capsule, plane) render as meshes. umbra
  leaves out curves, points and volumes, with a warning.
- **Light**: light travels from a light to the camera, by way of any number
  of surfaces. Lights absorb what reaches them.
- **Lights**: the sphere, rect, disk, cylinder, distant and dome lights of
  UsdLux, OpenUSD's own lights. umbra honors their intensity, exposure,
  color, color temperature, cone, and `normalize`. Some parts of a light
  render in a simpler form, each with a warning:
  - an IES profile, a file that says how a real lamp spreads its light:
    umbra spreads its light evenly over the light's directions;
  - the texture of a rect light or a dome light: umbra leaves it out, and
    the light has one color.

  A sphere light with `treatAsPoint`, or of radius 0 with `normalize`, is a
  point light. Some lights light nothing, with a warning: meshes that glow
  (MeshLightAPI), and the other lights whose size is zero. umbra ignores
  these controls, with a warning: light filters, light linking, shadow
  controls, `diffuse` and `specular`, `shaping:focus`,
  `shaping:cone:softness` and `shaping:ies:angleScale`.
- **Materials**: every surface is matte, in the base color of its material.
  A matte surface sends light to all sides alike, as chalk does. For a
  UsdPreviewSurface, the base color is its diffuse color. For a MaterialX
  standard, OpenPBR or glTF surface, it is the surface's base color. These
  surfaces render as a gray that sends back 18% of the light:
  - one whose base color comes from a texture, or from a value stored on the
    mesh (a primvar);
  - a mesh without a material, also when it has a `displayColor`;
  - one whose material umbra cannot translate, with a warning.
- **Cameras**: perspective and orthographic cameras. umbra honors their lens
  (focal length, aperture, f-stop and focus distance), physical exposure and
  shutter. What moves while the shutter is open shows blurred.
- **Frames**: `--frames` and `--step` choose the time codes. By default, a
  run renders from the stage's start time code to its end time code. Each
  frame has noise of its own, which depends on the frame's place in the run.
  So the same time code may have other noise in a run over other frames.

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
  of `--frames`, or of the stage without it, such as `1-24`. When `--step`
  is not 1, `x<step>` follows them: `1-24x2`. A stage with no time codes and
  no `--frames` renders its default time alone, into `default`. A run with
  `--crop` adds `.crop-` and the crop: `1-24.crop-256x256+812+440` (see
  [Rendering a part of the image](#rendering-a-part-of-the-image)).

So each run has its own images, checkpoints and stats files, and no run
refuses or deletes another's. A preview and a final render of one scene sit
side by side. So do the tasks of a render farm, many machines that share out
a job. Each renders frames of its own, with one `--root` on a shared disk.

A run directory holds these files:

- each render product, where its `productName` says, relative to the run
  directory;
- one `stats.<frame>.json` per frame (see
  [Reporting a render's figures](diagnostics.md#reporting-a-renders-figures));
- one `checkpoint.<frame>` for each unfinished frame, or `checkpoint` for the
  default time: a file from which umbra goes on with that frame. umbra writes it
  every 15 minutes while the frame renders, when the run suspends, and when
  `--to-pass` stops the frame. It deletes it once the frame is finished (see
  [Suspending and cancelling a render](#suspending-and-cancelling-a-render)).

So the files of a frame say how far it is:

| The files of the frame | The frame |
| --- | --- |
| none | has not started. |
| a checkpoint, and no image | is in progress, with nothing to see yet. |
| a checkpoint and its images | is in progress, and can be seen. The images have fewer samples than they will have. |
| the images of all its products, and no checkpoint | is finished. |

Every image of a run lies in its run directory. umbra refuses a `productName`
that leads out of it, with a usage error (exit status 2): an absolute path, or
one that climbs out with `..`, such as `../beauty.$F4.exr`. To write elsewhere,
choose the root with `--root`.

`umbra encode` writes each product's movie beside the run directories, in
`<root>/<scene>/<settings>/` (see [Making a movie](#making-a-movie)).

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
| holds a checkpoint | resumes, and skips the frames that are finished (see [Resuming a render](#resuming-a-render)). |
| holds anything else | is refused with a usage error, before it renders anything. |

"Anything else" may be one of these:

- the images and stats of a run that completed;
- the images and stats of a run that was killed or cancelled before its first
  checkpoint, or that renders at this moment and has not written one;
- files you put there.

The usage error names the run directory, and says to remove it to render
again. umbra never deletes a file of yours. It never deletes a frame it
cannot tell is finished. On a cluster, only the coordinator node writes files
there.

## Choosing the devices

```sh
umbra devices                                  # the devices umbra can render on
umbra render scene.usda                        # render on every CPU
umbra render scene.usda --devices=all,gpu      # render on every GPU
umbra render scene.usda --devices=gpu0,gpu3    # render on these GPUs alone
```

A device is one of two things:

- `cpu0`, `cpu1`, …: a NUMA node, a group of CPU cores with memory of their
  own. Many machines have one NUMA node, and one with two processors often
  has two;
- `gpu0`, `gpu1`, …: an NVIDIA GPU.

`umbra devices` lists every NUMA node and every GPU. It says which GPUs
umbra can use.

`umbra devices --json` prints the list as one line of JSON, for a script. Here
is the line of a machine with one NUMA node, one GPU that umbra can use and one
that it cannot, broken to fit:

```json
{"devices":[{"name":"cpu0","kind":"cpu"},{"name":"gpu0","kind":"gpu"}],
 "unusable_gpus":[{"name":"NVIDIA GeForce RTX 4090","reason":"older than sm_120"}],
 "gpu_error":null,
 "cpus":[{"name":"cpu0","model":"AMD EPYC 9354","numa_node":0,"cores":32,
          "threads":64,"memory_bytes":137438953472,"cache_line_bytes":64,
          "core_groups":[{"cores":32,"caches":[
            {"name":"L1d","size_bytes":32768,"cores_per_instance":1,"instances":32},
            {"name":"L3","size_bytes":33554432,"cores_per_instance":8,"instances":4}]}]}],
 "gpus":[{"name":"gpu0","ordinal":0,"product":"NVIDIA RTX PRO 6000",
          "compute_capability":"12.0","memory_bytes":103079215104,"numa_node":0,
          "usable":true,"reason":null},
         {"name":null,"ordinal":1,"product":"NVIDIA GeForce RTX 4090",
          "compute_capability":"8.9","memory_bytes":25757220864,"numa_node":null,
          "usable":false,"reason":"older than sm_120"}],
 "driver":"580.82"}
```

- `devices` holds the devices that `--devices` can name. `kind` is `cpu` or
  `gpu`.
- `unusable_gpus` holds the GPUs that umbra cannot use, each with the reason.
  The name is empty when it cannot be read.
- `gpu_error` says why umbra could not look for GPUs, as on a machine without
  the NVIDIA driver. It is `null` when umbra could.
- `cpus` holds each NUMA node with CPUs: its device name, model, cores,
  threads and memory, the size of a cache line, and its groups of cores that
  are alike, each with its caches. A cache's `cores_per_instance` says how many
  cores share one of it, and `instances` how many of it the group has. A size
  that the machine does not give is 0.
- `gpus` holds every GPU, usable or not, in CUDA order: its device name, `null`
  for one that umbra cannot use, its CUDA ordinal, product name, compute
  capability as `<major>.<minor>`, memory, NUMA node (`null` when the machine
  does not say), whether umbra can use it, and why not.
- `driver` is the NVIDIA driver's version, `null` when umbra could not read it.

Sizes are in bytes.

The exit status is 0 in all these cases.

**A run renders on CPUs or on GPUs, never on both.** The two do not render
quite alike, for example at the edge of a hair. A frame that both rendered
could show a seam, and a movie could flicker. `--devices` says which kind, and
which devices of that kind:

| `--devices=` | Renders on |
| --- | --- |
| not given, or `all,cpu` | every NUMA node |
| `all,gpu` | every GPU that umbra can use |
| `cpu0` or `cpu0,cpu1` | the NUMA nodes named |
| `gpu0` or `gpu0,gpu3` | the GPUs named, in any order |
| `none,cpu` or `none,gpu` | no device of this machine: only the render nodes of a cluster render, on that kind (see [Clusters](#clusters)) |

Any other value is a usage error, which says what to write instead. `all` and
`none` need a kind, and names of both kinds do not go together.

umbra never changes the kind on its own. `--devices=all,gpu` on a machine
without a usable GPU is an error, and does not render on the CPUs. A run on
CPUs that leaves a usable GPU idle ends with a hint that says so (see
[Hints](diagnostics.md#hints-at-the-end-of-a-run)).

`umbra render` runs as two processes:

- a coordinator node, which reads the render settings and hands out the
  sample passes of each frame. It gathers what the render node rendered, and
  writes the images;
- a render node, which the coordinator node starts itself. The render node
  opens the scene and renders on the devices `--devices` names.

The two processes share no memory. They talk over the machine's own network
address, the loopback, as the render nodes of a cluster talk over the
network (see [Clusters](#clusters)).

On a terminal, two processes that write at once would spoil each other's
progress lines. So the coordinator node writes for both, and shows each line
of the render node above the progress lines. When stderr is not a terminal,
and with `-q`, there are no progress lines to spoil, and both processes write
on the same stderr.

## Path guiding

A path picks the direction of each bounce from the material alone. In a room
lit through a small window, few bounces find the window, and the image is
grainy. **Path guiding** learns, at the start of each frame, from which
directions light reaches each part of the scene, and sends more bounces that
way. The image converges to the same result, with less noise in each pass.

Path guiding is off until the stage turns it on, in its render settings:

```usda
def RenderSettings "final"
{
    bool umbra:pathGuiding = true
}
```

A guided pass takes longer than an unguided one, since each bounce asks the
field, and each frame waits for its learning phase. So guiding pays where it
saves more noise than that time would: compare a render with it and one
without, at equal time, and turn it on where it pays. A scene lit mostly by
the sun or the sky, directly, gains least.

What a frame learns is its **guiding field**. Each frame learns it in a
**learning phase**, before any pass of its image:

1. The coordinator node's own render node, the one that `umbra render`
   forks on its machine, renders a small image through each camera of the
   frame's products: 1 pixel in 16, 4 passes. Each bounce of its paths gives
   a light sample.
2. The coordinator node trains the field from the samples.
3. The two steps run 3 times more, the paths guided by the field so far.
4. The coordinator node sends the field to every render node, also to one
   that joins later. Every pass of the frame renders with it.

The phase has a progress line of its own, before those of the products, and
its time is not in the render's. With `--display`, the viewer shows the small
images first (see [Watching a render](#watching-a-render)). They go nowhere
else: not into the images, the checkpoint or a file. `--to-pass` counts the passes of the image
alone.

A frame renders unguided:

- when its stage does not author `umbra:pathGuiding`, or authors it as false;
- when the samples of the learning phase carry no light, as in a scene with no
  light. umbra warns.

**A guided run needs its own render node.** Only the render node that
`umbra render` forks on the coordinator node's machine learns: no render node
that joins from a cluster does. A run with `--devices=none,cpu` or
`--devices=none,gpu` forks none. So such a run fails when its stage turns path
guiding on, before it renders anything, also when it resumes a run:

```text
fatal: /Render/final: path guiding learns on the coordinator node's own render node, and --devices=none,cpu forks none: give the coordinator node devices, as with --devices=all,cpu, or set umbra:pathGuiding to false
```

There are two ways out, which the error names: give the coordinator node
devices, so that it forks a render node of its own, or turn path guiding
off. umbra does not render a guided stage unguided, since a frame of a shot
that renders unguided has other noise than its neighbors. A run with
`--devices=none,cpu` or `--devices=none,gpu` renders a stage that does not
turn path guiding on as any other run does.

A learning phase that fails ends the run with an error, as when the
coordinator node's own render node is lost before the field is trained, or
sends no light sample of a round for 15 s. The
frames before keep their checkpoints and images, and `--resume` goes on from
that frame. A suspend or a cancel during the phase works as it does during a
frame, and the resumed frame learns again.

**Seeing what guiding learned.** A `RenderVar` of `sourceName` `guiding` shows,
for the surface seen in each pixel, the direction from which the guiding field
expects the most light. It is a direction in world space, as the `normal` is,
and a viewer shows its X, Y and Z as red, green and blue. A wall that a window
lights points at the window. When a wall in the shade stays grainy, the var
tells whether the field found the window, or whether the noise has another
cause.

- It shows directions, not lights. A wall that light reaches by way of another
  wall points at that other wall. When light comes from two sides, only the
  stronger shows.
- Each pixel holds the mean of its samples' directions, so it is shorter than 1
  where they differ.
- Only light from in front of the surface counts: a wall never points behind
  itself.
- It is black where the ray meets nothing, where the field learned nothing, and
  in a frame that renders unguided. umbra warns once when a frame that renders
  unguided asks for it.
- Only a product that has it reads the field to show it.

Two runs of a stage on one machine give the same image, up to the rounding of
floats, whatever their numbers of threads and of render nodes. On machines of
other processors, the mean is the same, and the noise may differ.

## Rendering a range of frames

```sh
umbra render scene.usda --frames=1..24             # time codes 1 to 24, both included
umbra render scene.usda --frames=12                # one frame
umbra render scene.usda --frames=1..24 --step=2    # every other time code
```

By default, a run covers the stage's start to end time codes. Put `$F4` in a
product's name to write each frame to its own file (see
[Preparing a scene](#preparing-a-scene)). A run of several frames needs a
frame token in every product's name. Without one, each frame would replace
the last. The token must also tell the frames apart: with `--step=0.5`, use
`$FF`, since `$F4` gives frames 1 and 1.5 the same file. When two frames give
a product the same file, umbra refuses with a usage error before anything
renders. A run of one frame may name its product without a frame token.

A program that makes a movie of the images needs to know which moment each
one shows, and how fast the moments pass. So each file of a frame holds two
OpenEXR attributes, named values beside the pixels:

- `frame`: its time code;
- `framesPerSecond`: the stage's `timeCodesPerSecond`, as a fraction. It is
  24 when the stage says neither `timeCodesPerSecond` nor `framesPerSecond`.
  It counts time codes, and not files: `--step=2` does not change it.

Many rates are rounded where a scene writes them. For example, 23.976 stands
for 24000/1001, a rate that television uses. umbra turns the rate into a
fraction this way:

- A whole number is itself over 1: `24/1`.
- A decimal within 0.002 of one of television's rates (the NTSC rates) is
  that rate's exact fraction. 23.976 is `24000/1001`, and 29.97 is
  `30000/1001`. So are 59.94, 47.952 and 119.88.
- Any other rate is the closest fraction with a denominator of at most
  1000. That fraction is exact for up to three decimals: 12.5 is `25/2`.
- Some rates have no such fraction: 0, a negative rate, a rate below 1/2000
  and a rate above a million. A run with such a rate warns, and its files
  hold `frame` alone.

```sh
oiiotool --info -v output/scene/final/1-24/frame.0001.exr    # shows frame and framesPerSecond
```

Every file also holds OpenEXR's `chromaticities`. They say which red, green
and blue the numbers of the file stand for: those of ACEScg, a color space
made for rendering, with the white of ACES. A viewer that reads them shows
the right colors without being told.

## Reviewing a sequence before it is finished

```sh
umbra render shot010.usda --frames=1..240 --to-pass=64    # every frame, up to pass 64
umbra encode shot010.usda                                 # shot010-beauty.mp4, with noise
umbra render shot010.usda --frames=1..240                 # the rest of every frame
umbra encode shot010.usda --overwrite                     # shot010-beauty.mp4, final
```

umbra renders a frame in passes. A pass takes one sample of every pixel, and a
product has as many passes as its `umbra:samplesPerPixel`. Frames render to
their last pass one after another, so a mistake in the animation of frame 200
shows only once 199 frames have rendered in full.

`--to-pass=<pass>` stops every frame at that pass. The images are noisy, but the
whole sequence is there to see. When it is right, the same command without
`--to-pass` finishes it. No pass renders twice, and the final images are those
of a run without `--to-pass`, but for rounding in the last digits.

For each frame that has more passes than that, the run writes two things:

1. its checkpoint, from which the frame goes on (see
   [Suspending and cancelling a render](#suspending-and-cancelling-a-render));
2. its images, with the names of the final ones, and with their noise:
   `umbra denoise` can denoise them as any other frame. The header of each
   image says how many passes it holds, in `umbra:passes`: the fewest passes
   that any of its pixels holds.

The pass is counted from the first pass of the frame. So `--to-pass=256` after
`--to-pass=64` renders 192 more. A frame that is far enough already renders
nothing, and gets an image from its checkpoint if it lacks one. A product that
has no more passes than `--to-pass` is rendered to its end, and a frame whose
products all are is finished. The value is a whole number, 1 or more.

The run ends with exit status 3 when it leaves a frame unfinished, and says so:

```text
Every frame reached pass 64, and 240 of them have passes left; running the same command without --to-pass renders the rest
```

It ends with 0 when every frame is finished.

**The disk.** Each unfinished frame keeps its checkpoint, which holds every
render var as 32-bit floats, with little compression. They take much more room
than the images, so the run says how much before it starts:

```text
The checkpoints of the 240 frames left unfinished may take up to 118 GiB in 'output/shot010/final/1-240'
```

The run that finishes the frames deletes each checkpoint as it goes.

## Rendering a part of the image

```sh
umbra render shot010.usda --frames=12 --crop=256x256+812+440
```

`--crop=<W>x<H>+<X>+<Y>` renders one rectangle of the image, for this run
alone, and leaves the stage as it is. It is for a look at one detail, such
as the reflection in an eye, without the wait for the whole image at each
try. The rectangle is written as oiiotool writes its `--crop`:

- `W` and `H` are its width and its height, in pixels, each at least 1;
- `X` and `Y` are its left and its top pixel, counted from the top left of
  the image, as an image viewer counts them. An offset may be negative, as
  in `256x256-16-16`, to reach the overscan of a product that has one.

The pixels are those of the render settings' `resolution`. A product of
another resolution renders the same part of the image with its own pixels:
with settings of 1920 × 1080, `--crop=960x540+0+0` is the top left quarter of
every product, a 3840 × 2160 one included.

The scene may already ask for a part of the image: `dataWindowNDC`, on the
render settings or on a render product, gives the rectangle that a product
renders, as fractions of the image from its bottom left, `(xmin, ymin, xmax,
ymax)`. Its fallback, `(0, 0, 1, 1)`, is the whole image. A product with
`(0, 0, 0.5, 1)` renders its left half, and one with `(-0.1, -0.1, 1.1, 1.1)`
also renders a border beyond the image's edges, the overscan. With `--crop`,
each product renders the part that its own `dataWindowNDC` and the crop both
cover. A product that the crop leaves without a pixel does not render in that
run, and a warning says so:

```text
/Render/plate: the crop 256x256+812+440 holds no pixel of it, so it does not render in this run
```

A crop that leaves every product without a pixel is a usage error (exit
status 2), before the scene loads. So is a crop of another form, such as
`812,440,256,256`.

The images keep their place. Each EXR file holds the whole resolution as its
display window and the crop as its data window, so a viewer lays the crop over
the whole image. Each pixel of the crop holds the value it has in the whole
image, but for rounding in the last digits. Its denoise by `umbra denoise`
differs at the crop's edge: a denoise blends a pixel with its neighbors, and a
pixel at the edge lacks some of them. A frame with path guiding first learns from
the whole image, whatever the crop (see [Path guiding](#path-guiding)). Each
run learns another field, so its pixels differ from the whole image's as two
guided renders differ.

A cropped run writes into a run directory of its own, named after its frames
and its crop, such as `output/shot010/final/12-12.crop-256x256+812+440/`. So a
crop never overwrites or resumes the render of the whole image, and two crops
never meet. The same command with the same crop goes back to that directory,
as any run does (see [Where a render writes](#where-a-render-writes)).
`umbra encode` and `umbra stats` leave cropped runs out.

## Checking a render without rendering it

```sh
umbra render shot010.usda --frames=1..5 --step=2 --root=/mnt/renders --dry-run
```

`--dry-run` checks a run without rendering it. A render farm checks a job
this way before it queues it, so that a mistake shows at once and not hours
later. `--dry-run` takes every option of `umbra render`.

It opens the stage and its render settings without loading payloads, so it
is quick. It writes nothing and creates no directory. It checks:

- the options of the command;
- that the scene opens, and that its render settings exist;
- the frames, that a run of several frames has a frame token in every
  product's name, and that no two frames give a product the same file;
- with `--crop`, that the crop leaves a pixel to some product of every frame.

It does not check what belongs to the machine and the moment of the render:

- that the machine has the devices of `--devices`. The value itself is
  checked, so `--devices=all` is an error here too;
- the run directory. A run directory that holds the files of an earlier run
  still makes the real run stop (see
  [Where a render writes](#where-a-render-writes)). The dry run only lists the
  checkpoints that it finds, and refuses none;
- the name of a cluster, which another machine may hold.

The exit status is 0 when every check passes. It is 2 when one fails, with a
message that says why. That holds for a scene that does not open too, for
which a render exits with 1. It is 1 when umbra's libraries do not start. On
stdout, `--dry-run` prints one line of JSON with what it resolved:

```json
{"version":"0.5.0","commit":"0fcdbdb02ceb9c4e1d2a7b3f8e6d5c4b3a291807","scene":"shot010","settings":"final","directory":"/mnt/renders/shot010/final","run_directory":"/mnt/renders/shot010/final/1-5x2","crop":null,"frames":[1.0,3.0,5.0],"checkpoints":{"1-24":"gpu"}}
```

- `version` and `commit` say which umbra this is. The commit names the
  source code it was built from, in full. `umbra version --build-options`
  shows both, with the commit cut to its first 12 digits. The commit ends in
  `-dirty` when that code had changes that no commit holds. It is `unknown`
  when umbra was built outside a git checkout. penumbra refuses a line that
  another build of umbra wrote.
- `scene` and `settings` are the names that the run directory's path takes.
- `directory` is `<root>/<scene>/<settings>`, absolute. It is the parent of
  the run directories (see [Where a render writes](#where-a-render-writes)).
- `run_directory` is the run directory of this run, absolute. With `--crop`,
  its name ends in the crop's suffix.
- `crop` is the crop of `--crop`, as `"256x256+812+440"`, or `null` for the
  whole image.
- `frames` are the time codes the run would render, after `--step`. Without
  `--frames`, they cover the stage's range. They are `[null]` for a stage
  that renders its default time alone.
- `checkpoints` holds each run directory of `directory` that has a checkpoint,
  whatever its frames, but for cropped runs, with the kind of device of its run: `"cpu"` or `"gpu"`.
  The kind is `null` when no checkpoint there says it, as when they are
  damaged. A run resumes only on that kind. `checkpoints` is `{}` when there is
  no checkpoint.

## Checking that a frame fits the devices

```sh
umbra check shot010.usda
```

`umbra check` says whether a frame of a scene fits each device of the
machine, and what takes the memory. A frame that does not fit a GPU stops a
render only once the render has loaded the scene, which may be hours into a
farm's queue. `umbra check` finds it before the job is submitted.

It loads the whole stage, payloads included, and syncs the frame as a render
does, with the subdivision surfaces diced. So it takes about as long as a
render takes to reach its first pass. Then each device estimates the memory
that it would hold for the frame. It renders nothing, writes no file and
creates no run directory.

It takes these options:

- `--devices` checks the devices that it names, as `umbra render` takes them
  (see [Choosing the devices](#choosing-the-devices)). Without it, umbra checks
  every device of the machine, the CPUs and the GPUs together.
- `--frames` checks each frame of a range, as `umbra render` takes it, at a
  step of 1. Without it, umbra checks the first frame of the stage, or its
  default time when the stage has no range. Each frame is synced in full, so a
  range takes as many syncs.
- `--render-settings` names the RenderSettings prim, as `umbra render` takes
  it.
- `--json` prints the figures as one line of JSON, instead of the text.

The devices of the same kind and memory, whose estimates agree, share one
line. Each line gives a verdict:

- `it fits`: the most the frame may take fits the device's memory.
- `it does not fit`: the least the frame may take is above the device's
  memory. The line says by how many bytes.
- `it cannot tell`: the device's memory lies between the least and the most.
  The line names the kind of memory whose range is the widest, which decides
  it.
- `its memory is unknown`: the device does not say how much memory it has,
  and gets no verdict.

An estimate is a range, since some memory depends on the render: the size of
an acceleration structure, for example, is known only once it is built. With
`--frames`, a device is judged by the frame it fits worst, and the line names
that frame.

```text
cpu0: it fits. 30.7 – 109 GiB, of 126 GiB.

gpu0: it does not fit. 45.9 GiB, of 15.9 GiB: 30 GiB too much.

  45.5 GiB  /root
  32.1 GiB  ├── alab_set01
  14.9 GiB  │   ├── lab_structure01_0001
  5.49 GiB  │   │   ├── structure_roof_0001
  1.83 GiB  │   │   │   ├── …/CeramicPlates_M_geo            13591044 triangles
   950 MiB  │   │   │   ├── …/bigPlasticPanels_M_geo         6885736 triangles
  …
  13.2 GiB  ├── dmp_skydome_alab01
  13.2 GiB  │   └── GEO
  13.2 GiB  │       └── L000_M_geo                           112179524 triangles
  …
   4.5 KiB  /UsdNiPropagatedPrototypes
   4.5 KiB  └── the rest                                     304 nodes
       0 B  the rest of /                                    45 nodes
   437 MiB  not of a prim                                    paths 312 MiB, films 121 MiB, structures 3.6 MiB
```

Under a line that does not say `it fits` comes the tree of what takes the
memory, as `du` shows a directory. Each row gives the bytes, the prim, and a
note. A prim's bytes hold those of the prims under it. A row shows the rest
of its path under the row above, `the rest` for the prims too small to show,
and the whole path otherwise, or `…/` and its last name when the path is
long:

- a prim that an instance holds appears under the place of the instance, as
  its prototype's path, with the number of instances. A point instancer's
  instances all sit at its own path;
- a texture or a material that several prims use is counted once, at the
  prim above all of them, with the number of its users;
- a mesh's note gives its triangles, after dicing;
- `the rest` holds the prims under the row above too small to show, and its
  note says how many there are;
- `not of a prim` holds what the device holds for the whole frame: the films
  and the paths in flight, for example. Its note names the kinds that take the
  most.

With `--frames`, each row's bytes are its most over the frames, and its note
names the frame. The rows of a parent and its children may then come from
different frames, so they need not add up to the line, which gives the frame
that decides the verdict.

After the trees come the hints that the check finds, as at the end of a run
(see [The memory a frame takes](diagnostics.md#the-memory-a-frame-takes)).

The exit status is 0 when a device fits every frame checked. It is 1 when no
device fits, or when none can tell, and when umbra fails, as when the scene
does not open. It is 2 on a usage error.

With `--json`, stdout holds one line of JSON:

```json
{"schema":1,"version":"0.7.0","commit":"0fcdbdb02ceb9c4e1d2a7b3f8e6d5c4b3a291807","scene":"shot010","settings":"final","frames":[1001.0],"fits":true,"groups":[{"devices":["cpu0"],"kind":"cpu","capacity_bytes":135291469824,"verdict":"fits","frame":0,"minimum_bytes":34707456,"maximum_bytes":34734080,"too_many_bytes":0,"deciding_kind":null,"tree":{"name":"/","kind":"stage","minimum_bytes":21548,"maximum_bytes":21548,"kinds":{"points":[576,576]},"users":0,"instances":0,"triangles":null,"folded":0,"frame":0,"children":[]},"not_of_a_prim":{"name":"not of a prim","kind":"not_of_a_prim","minimum_bytes":34685908,"maximum_bytes":34712532,"kinds":{"paths":[19333120,19333120]},"users":0,"instances":0,"triangles":null,"folded":0,"frame":0,"children":[]}}],"hints":[]}
```

- `schema` is the version of the fields, 1.
- `version`, `commit`, `scene` and `settings` are as in `--dry-run`'s line
  (see [Checking a render without rendering it](#checking-a-render-without-rendering-it)).
- `frames` are the time codes checked, or `[null]` for the default time.
- `fits` says whether a device fits, as the exit status does.
- `groups` holds each group of devices. `capacity_bytes` is `null` for a
  device whose memory is unknown. `verdict` is `fits`, `does_not_fit`,
  `cannot_tell` or `no_capacity`. `frame` is the position, in `frames`, of the
  frame that decides the verdict. `minimum_bytes` and `maximum_bytes` are that
  frame's range, `too_many_bytes` the bytes beyond the memory when it does
  not fit, and `deciding_kind` the kind that decides when it cannot tell.
- `tree` is the tree as the text shows it, from the stage's root, and
  `not_of_a_prim` its row of no prim. Each node has its `name`, its `kind`
  (`stage`, `placed`, `not_of_a_prim` or `rest`), its range, its bytes of each
  kind of memory as `[minimum, maximum]`, its `users`, `instances`,
  `triangles` (`null` for no mesh), the number of nodes `folded` into a
  `rest` node, the `frame` of its range, and its `children`.
- `hints` holds the hints, each with its `rule`, `devices`, `finding`,
  `remedy` and `figures`.

## Denoising the frames

```sh
umbra render shot010.usda --frames=1..120      # output/shot010/<settings>/1-120/beauty.0001.exr, ...
umbra denoise shot010.usda                     # adds the layer umbraDenoise to each frame's file
umbra encode shot010.usda
```

`umbra denoise` takes the noise out of the frames that a scene's runs have
rendered. It reads the color, the albedo and the normal from each frame's file,
denoises them with Open Image Denoise, on the CPU or on GPUs, and adds the
result to the same file, as the layer `umbraDenoise`. Every other layer and
attribute of the file keeps its value. The attribute `umbra:denoiseDevice` says
where the frame was denoised: `cpu` or `gpu`. The denoise renders nothing
again, so it can be run again at any time.

`umbra denoise` takes the scene and the options of the runs, as `umbra encode`
does: `--render-settings=<name>` and `--root=<dir>`. It denoises every frame of
every product in every run directory of `<root>/<scene>/<settings>/`, of
animations and of single images alike.

| Option | What it does |
| --- | --- |
| `--devices=<list>` | the devices to denoise on, of one kind, with the syntax of `umbra render`: `all,cpu`, `all,gpu`, or names such as `cpu0` or `gpu0,gpu1`. The default is `all,cpu`: one denoiser on every thread of the machine. Named CPU nodes keep the denoiser on their cores. With GPUs, one denoiser runs on each, and each takes the next frame to denoise |
| `--frames=<start>..<end>` | denoises the frames whose time codes lie in the range, both included, with the syntax of `umbra render`. Frames that are not on disk are counted, and are no error |
| `--exclude-product=<productName>` | leaves out the product of this `productName`. It may be given more than once. Settings without products have one product, the implicit one, which this option names by the name of its files: `shot010.$FF.exr` for `shot010.usda` |
| `--overwrite` | denoises again the frames that already have the layer `umbraDenoise`. Without it, they are skipped and counted |

Only the layer `umbraDenoise` counts as denoised. A frame with a layer of
another name, such as `denoised`, is denoised like any other.

A frame that is not finished, after `--to-pass` or a suspend, is denoised too,
and counted apart. Its run directory holds its checkpoint, and its image changes
when the run goes on.

A render that writes a frame again while `umbra denoise` denoises it keeps its
file. Before `umbra denoise` replaces a frame's file, it checks that the file is
still the one that it read. When it is not, the command drops its result, and
counts the frame as changed. Running the command again denoises it. A file that
is gone when its denoise starts counts as not found.

`umbra denoise` fails with a usage error (exit status 2) before it writes
anything, when:

- no RenderSettings prim has the name of `--render-settings`, or several
  have it;
- there is no run directory;
- a name of `--exclude-product` is no product's `productName`;
- a product with a color var has no var of the albedo or of the normal, even
  when none of its frames is on disk. The implicit product, which holds the
  color alone, is refused so unless `--exclude-product` names it. The error
  names the product, what it lacks, and the `--exclude-product` that leaves it
  out;
- a product with a color var lacks the color, the albedo or the normal in any
  of its frames within `--frames`, which the command reads from the header of
  each of those frames' files. A frame outside `--frames` is not checked for
  them. The error names the product, what it lacks, and the
  `--exclude-product` that leaves it out;
- two run directories hold the same frame of a product. The error names the
  frames and the directories;
- `--devices` is `none,cpu` or `none,gpu`: `umbra denoise` has no render nodes,
  and denoises on the devices of its own machine alone;
- the machine lacks the devices of `--devices`, such as `all,gpu` on a machine
  without a usable GPU. The error says why. The command never denoises on the
  other kind in their place;
- the command would denoise frames of a product on one kind of device, while
  other frames of that product keep the layer `umbraDenoise` of the other
  kind: frames outside `--frames`, or skipped for their layer. The CPU and the
  GPU need not give the same result, so a product's frames are denoised on one
  kind, and an animation does not change where nothing moves. The error names
  the product and the two ways out: the same kind, or `--overwrite` over all
  the product's frames.

A product without a color var has nothing to denoise. It is left out without an
error, and the summary names it.

While it runs, `umbra denoise` shows the progress of each frame, with its place
among the frames to denoise, such as `Denoising <file> (3 of 24)`. It ends with
one line:

```text
Denoised 240 frames in 4 min 10 s, 2 of them not finished; skipped 0 with the layer umbraDenoise, 0 changed during their denoise, 0 not found; left out /Render/depth (no color var)
```

A failure midway, such as a file that cannot be read or written, or a denoiser
that fails, ends the command with exit status 1. A GPU that fails is such a
failure: the other GPUs finish the frame that each denoises, and take no other.
The frames already denoised keep their layer.

When it ends, `umbra denoise` writes the figures of the frames it denoised into
`stats.denoise.json`, in the settings' directory, beside the run directories:
one entry per product and frame, with the time of its denoise, the kind of
device and whether the frame was not finished. Each command joins its frames
into the file and keeps those of the commands before it, so the file covers
every frame denoised, whichever command denoised it. A frame that the command
takes and that ends without the layer, because its file changed or was gone,
loses its entry. `umbra stats` shows the figures after the frames
([apps/umbra/diagnostics.md](diagnostics.md#the-figures-of-the-denoise)
describes the file). A file of figures that cannot be written ends the command
with exit status 1, after the frames are denoised. A failure midway, and a
refusal, leave the file as it was.

### Checking a denoise without denoising

```sh
umbra denoise shot010.usda --dry-run   # one line of JSON, and exit status 0 or 2
```

A render farm wants to know that a denoise can run before it queues it,
perhaps before the frames are rendered. `umbra denoise --dry-run` makes every
check that needs no frame. It opens the stage and its render settings without
their payloads, and checks the products and their vars, as `umbra denoise`
does before it reads the frames: a product with a color var and without a var
of the albedo or of the normal is refused, and so is a name of
`--exclude-product` that names no product. It reads no run directory and no
frame, and writes nothing. It reads `--devices`, and refuses a malformed one,
but looks for no device: the devices are those of the machine that denoises.

It exits with 0 when the checks pass, and prints one line of JSON on stdout, as
`umbra render --dry-run` does. Here it is broken to fit:

```json
{"version":"0.5.0","commit":"0fcdbdb02ceb9c4e1d2a7b3f8e6d5c4b3a291807",
 "scene":"shot010","settings":"final","directory":"/mnt/renders/shot010/final"}
```

- `version` and `commit` are umbra's build, with the commit in full.
- `scene` is the scene file's name without its extension, and `settings` the
  name of the RenderSettings prim.
- `directory` is the settings' directory, as an absolute path.

It exits with 2, and the message of the command, when a check fails, also when
the scene cannot be read. It exits with 1 when its libraries fail to
initialize.

### Stopping a denoise

A denoise of many frames takes long, and a render farm may stop it with
SIGTERM, or a user with Ctrl-C (SIGINT):

| Exit status | When |
| --- | --- |
| 0 | every frame was handled |
| 75 | it received SIGTERM or SIGINT |
| 1 | a failure midway, or a file of figures that cannot be written |
| 2 | a usage error, found before anything is written |

On either signal, each denoiser of `umbra denoise` finishes the frame that it
is denoising, writes it, and takes no other. It ends with its summary line, writes the
figures of the frames it denoised into `stats.denoise.json`, then prints a
warning that says how many frames it left, and exits with 75:

```text
denoise: stopped, with 12 frames left; the same command denoises them
```

Going on is running the same command again. It skips the frames that have the
layer `umbraDenoise`, and denoises the rest. There is no checkpoint. A signal
that comes during the checks stops the command once they end, with nothing
written.

A second signal changes nothing, and says so:

```text
already stopping; Ctrl-\ ends at once
```

Only Ctrl-\ (SIGQUIT) ends umbra at once (see
[Where umbra is working](diagnostics.md#where-umbra-is-working)). A frame's file
is replaced only once its result is whole, so every file stays whole, and the
next command denoises the frame that was in progress.

## Making a movie

```sh
umbra render shot010.usda --frames=1..120      # output/shot010/<settings>/1-120/beauty.0001.exr, ...
umbra render shot010.usda --frames=121..240    # output/shot010/<settings>/121-240/beauty.0121.exr, ...
umbra encode shot010.usda                      # output/shot010/<settings>/shot010-beauty.mp4, of frames 1 to 240
```

`umbra encode` turns the frames of a scene's runs into one movie per render
product. A movie is an MP4 file. Its pictures are compressed in the format
AV1, and their colors are HDR10: they can be much brighter than an ordinary
picture. Current browsers and players that read AV1 play it.

`umbra encode` takes the scene and the options of the runs it encodes:
`--render-settings=<name>` and `--root=<dir>`. It finds their directory,
`<root>/<scene>/<settings>/`, as `umbra render` does. It joins every run
directory there that is named after frames, as `umbra render` names one. The
frames of a render farm's tasks thus make one movie, though each task
renders into a run directory of its own.

`umbra encode` reads the render settings from the scene, without its
payloads. So the scene must still be there.

For each product whose `productName` has a frame token, `umbra encode`
gathers the product's frames from every run directory. It writes the movie
beside the run directories. A product without a frame token holds one image,
which makes no movie. umbra leaves it out with a warning.

The movie has the name of the scene, and then the product's file name without
its frame token and extension. The name is the same whether the frames are
finished or not:

| Product | Movie |
| --- | --- |
| `beauty.$F4.exr` of `shot010.usda` | `shot010-beauty.mp4` |
| settings of `shot010.usda` without products | `shot010.mp4` |

A frame is not finished when its run directory holds its checkpoint. Its image
may be there all the same, with more noise than the final one: `--to-pass` and
a suspend write it (see
[Reviewing a sequence before it is
finished](#reviewing-a-sequence-before-it-is-finished)). `umbra encode` then
makes the movie, and warns of how many frames are not finished:

```text
warning: encode: 240 frames are not finished, and the movie shows the noise they still have
```

**A movie that exists.** `umbra encode` replaces nothing without
`--overwrite`. A movie that exists is a usage error, found before anything is
encoded, and the error names each movie there:

```text
error: encode: 'output/shot010/final/shot010-beauty.mp4' exists already; give --overwrite to replace it
```

With `--overwrite`, the new movie replaces the old one once it is complete.
Until then the old movie stays, so a failed or stopped encode leaves it as it
was.

`umbra encode` fails with a usage error (exit status 2) before it encodes
anything, when:

- no RenderSettings prim has the name of `--render-settings`, or several
  have it;
- there is no run directory of frames;
- a run directory lacks the image of a frame that its name gives, for a
  product that `umbra encode` encodes. The error names the directory and the
  first frame missing (see below);
- no product has a frame token, or two products would make the same movie;
- a product with a frame token has no frames, as after a rename in the
  scene;
- two run directories hold the same frame of a product, as when a range
  was rendered again with other frames (`1-120/` beside `1-240/`). The
  error lists the frames and the directories of each. umbra never picks
  one: delete the run directory that does not belong;
- a frame lacks `frame` or `framesPerSecond`;
- the frames disagree on their rate, their size (the display window) or the
  shape of their pixels (the pixel aspect ratio);
- the width or the height of the image is odd;
- the frames are not evenly spaced, or some are missing between two run
  directories, such as `1-24/` and `49-72/`. The error lists the missing
  ones with the run directories it searched;
- some frames of a product have the layer `umbraDenoise` and others do not,
  and there is no `--layer` (see below). The error lists the frames without
  it;
- the frames lack the layer to show, or none has `umbraDenoise`, the product
  has no color var, and there is no `--layer`;
- the layer to show lacks one of the channels R, G and B, as `depth` does;
- a movie it would write exists, without `--overwrite`. The error names each
  movie there and says to give `--overwrite`.

The name of a run directory gives its frames. The directory `1-24/` has the
frames 1 to 24, and `1-24x2/` has 1, 3, 5 and so on, up to 23. A run that
stopped early lacks its last frames, so `umbra encode` refuses it. When it
holds a checkpoint, render it to the end, or up to a pass with `--to-pass`. When
it holds none, as after a kill in its first minutes or once somebody has deleted
an image, remove its directory and render it again.

The movie plays at `framesPerSecond` over the time codes between two frames.
Take frames rendered with `--step=2` from a stage of 24 time codes per
second. They play at 24 / 2 = 12 frames per second, so the movie lasts as
long as the animation. No option sets the rate.

Each picture is the whole image of its frame, the display window. A frame may
hold pixels for a part of it only, its data window. The picture is black
elsewhere. The picture shows one layer of the product, the same in every
frame. `--layer=<name>`, when given, names it, and decides alone. Without
it, `umbra encode` reads which frames of the product have the layer
`umbraDenoise`, which `umbra denoise` adds (see [Denoising the
frames](#denoising-the-frames)), before it encodes anything:

| The frames of the product | The movie |
| --- | --- |
| all have `umbraDenoise` | shows `umbraDenoise` |
| none has it | shows the color var, and a warning says that the movie has its noise |
| some have it | is refused, with exit status 2, since it would flicker between clean and noisy frames |

The refusal lists the frames without the layer, and gives both ways out:
run `umbra denoise` on them, or give `--layer=color` to show the color with
its noise. A layer named `denoised`, which frames of an earlier build hold,
is not the layer `umbraDenoise`. The color var is the first var whose
`sourceName` is the color, whatever its prim is named.

**Colors.** An image of umbra holds light, with no upper limit. A screen has
one. So umbra maps the light to what a screen can show, with OpenColorIO, a
library for color. It takes the display `Rec.2100-PQ - Display` and its view
`ACES 2.0 - HDR 1000 nits (P3 D65)`. They come from the config that `$OCIO`
names, or else from OpenColorIO's built-in CG config. The brightest color of
the movie is 1000 cd/m², or nits, the unit of a screen's brightness. The
colors stay within those that a digital cinema projector shows (P3-D65).

**What the file says of itself.** A player has to know how to read the
numbers. The movie is 10-bit Y′CbCr 4:2:0 with BT.2020's matrix, in limited
range. In 4:2:0, each block of 2 by 2 pixels has one color sample. It lies on
the block's top left pixel, as BT.2020 asks, and the file says so. The movie is
marked as having BT.2020's primaries, and PQ, the curve that turns a number
into a brightness. It names the screen the view is made for
(P3-D65, 0.0001 to 1000 cd/m²). It also gives two brightnesses that umbra
measures: MaxCLL, that of the brightest pixel, and MaxFALL, the mean of the
brightest picture. An HDR screen shows the highlights. On an ordinary screen,
the player darkens them to what the screen can show.

**Quality.** The library libaom compresses the pictures, at a constant
quality: `cq-level` 20, with `cpu-used` 6. It works on every hardware thread.
No option changes these values. They keep the noise and the smooth gradients
of a render free of visible faults.

`umbra encode` reads the frames twice. The first pass measures MaxCLL and
MaxFALL, and the second encodes. The progress of both goes to stderr. It
writes the movie into its name with `.tmp` appended, and renames the file
when the movie is complete. So an encode that fails leaves no movie behind. A
summary line ends it, with the rate, the size, MaxCLL and MaxFALL.

### The figures of the movies

`umbra encode` ends by writing the figures of its movies into
`stats.encode.json`, in the settings' directory, beside the movies:

```text
output/shot010/final/
├── 1-24/
├── shot010-beauty.mp4
└── stats.encode.json
```

The file holds one entry per movie, under the movie's name. A movie in a
subdirectory, such as `color/shot010-beauty.mp4`, is named by that path. Each
entry gives the product, the layer that the movie shows, its frames, how many
of them are not finished, its rate and picture, the size of its file, MaxCLL
and MaxFALL, the time of its two passes, and when it was encoded. [The figures
of the movies](diagnostics.md#the-figures-of-the-movies) describes each field.
`umbra stats` shows them after the frames (see [Reading a run's
figures](#reading-a-runs-figures)).

Each `umbra encode` writes the whole file, with the movies it wrote, and nothing
of the file before it. So after an encode of one movie, the file holds that
movie alone. When a movie fails, the file holds the movies before it, and the
command ends with the movie's error (exit status 1). When SIGTERM stops a
movie, the file holds the movies before it too (exit status 75, see [Stopping
an encode](#stopping-an-encode)). A command refused before it encodes
anything, with exit status 2, and a dry run, leave the file as it was. The file is
written under another name first, and renamed when it is whole, so it is
never half a file. Of two encodes at once, the file of the last to end stays.

### Checking an encode without encoding

```sh
umbra encode shot010.usda --dry-run    # one line of JSON, and exit status 0 or 2
```

A render farm wants to know that an encode can run before it queues it,
perhaps before the frames are rendered. `umbra encode --dry-run` makes every
check that needs no frame. It opens the stage and its render settings without
their payloads, and checks the products, their frame tokens, the names of
their movies, and that no movie exists, unless `--overwrite` is given. It reads
no run directory and no frame, and writes nothing.

It exits with 0 when the checks pass, and prints one line of JSON on stdout, as
`umbra render --dry-run` does. Here it is broken to fit:

```json
{"version":"0.5.0","commit":"0fcdbdb02ceb9c4e1d2a7b3f8e6d5c4b3a291807",
 "scene":"shot010","settings":"final","directory":"/mnt/renders/shot010/final",
 "movies":["/mnt/renders/shot010/final/shot010-beauty.mp4"]}
```

- `version` and `commit` are umbra's build, with the commit in full.
- `scene` is the scene file's name without its extension, and `settings` the
  name of the RenderSettings prim.
- `directory` is the settings' directory, and `movies` holds the file of each
  movie, both as absolute paths.

It exits with 2, and the message of the command, when a check fails, also when
the scene cannot be read. It exits with 1 when its libraries fail to
initialize.

### Stopping an encode

An encode takes long, and a render farm may stop it with SIGTERM, or a user
with Ctrl-C (SIGINT):

| Exit status | When |
| --- | --- |
| 0 | every movie was written |
| 75 | it received SIGTERM or SIGINT |
| 1 | a failure midway |
| 2 | a usage error, found before anything is encoded |

On either signal, `umbra encode` stops the movie that it is encoding before its
next frame, and removes its temporary file. The movies that are complete stay,
and it exits with 75. `stats.encode.json` holds the figures of the movies that
are complete, as after a failure midway. The same command with `--overwrite`
encodes every movie again.

A signal that comes during the checks stops the encode once the step in
progress ends. A stop before the first movie is complete writes nothing, not
even `stats.encode.json`, as a refused command does.

A second signal changes nothing, and says so:

```text
already stopping; Ctrl-\ ends at once
```

Only Ctrl-\ (SIGQUIT) ends umbra at once (see
[Where umbra is working](diagnostics.md#where-umbra-is-working)). Its temporary
file may then be left, but no movie is ever half written.

### Reading a movie

ffprobe is a tool of FFmpeg that says what a movie file holds: the codec, the
picture's size and format, its colors, the rate and the number of frames. The
development image has it. umbra's release image does not, and any other
ffprobe reads the movie as well.

```sh
ffprobe -v error -of default=noprint_wrappers=1 \
  -show_entries stream=codec_name,width,height,pix_fmt,color_range,color_space,color_primaries,color_transfer,r_frame_rate,nb_frames:format=duration \
  output/shot010/final/shot010-beauty.mp4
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

`pix_fmt` is 10-bit 4:2:0. `color_range` is limited range (`tv`). The three
lines after it are BT.2020's matrix, its primaries, and PQ (`smpte2084`).
An ffprobe that can decode AV1 also gives `chroma_location=topleft`, the place
of the color samples. The development image's ffprobe has no decoder, and gives
`unspecified` for every AV1 file.
`ffprobe -v error -show_streams <movie>` shows every figure of the stream.
Its side data holds the screen that the movie is made for, MaxCLL and
MaxFALL.

[mpv](https://mpv.io) plays the movie, on an ordinary screen too:
`mpv output/shot010/final/shot010-beauty.mp4`. Neither umbra's release image nor
its development image has it: install it where you watch.

## Reading a run's figures

Every frame of a run writes a file of figures, `stats.<frame>.json`.
`umbra stats` reads the files of a scene's runs and shows where the time and
the memory went: in which phase, on which render node and on which device. It
finds the runs as `umbra encode` does: in `<root>/<scene>/<settings>/`, with
`--root` and `--render-settings` as `umbra render` takes them. A render ends
with the command to type for its scene, with the options it was given. For
example:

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
directory whose frames do not belong.

A run that holds a checkpoint has not completed. A frame that is not finished
has no stats file. A run without a checkpoint has not completed either when it
lacks the stats file of a frame that its directory's name gives. The run of the
default time has one frame. Such runs join with the frames whose stats files
exist. The totals name each, with how many frames it has written:

```text
  runs not completed: 25-48 (12 of 24 frames)
```

When the runs hold one frame, or `--frame` chooses one, `umbra stats` shows
that frame in detail. Each line holds one figure, or one subject with its
figures:

```text
Run: examples/cornell_box.usda, /Render/final, umbra 0.5.0 (a1b2c3d4e5f6, Release)
Frame default: 8.59 s
  render: 8.50 s (99%)
  write: 88 ms (1%)
  peak RSS: 542 MiB, coordinator node
Product output/cornell_box/final/default/cornell_box.exr
  pixels: 262,144
  samples per pixel: 256
  films: 9
  write: 88 ms, 1.84 MiB, 4 vars, 11 channels, zip
  write IO: blocked 0 ms, 0 major faults, 0 B read, 1.84 MiB written
Render node 1 (render-01)
  passes: 256, 30.2 passes/s
  films: 9 films, 108 MiB received, 13.3 MB/s, every 944 ms, target 1.00 s, cost 21 ms
  film wait: 5 ms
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

The first line names the run, and the build of umbra that rendered it: its
version, its commit and its build type. The frame's time comes next, split by
phase. Then come each product, each render node and each of its devices, and
last the frame's hints (see [Hints at the end of a
run](diagnostics.md#hints-at-the-end-of-a-run)). A line whose figures the file
lacks is left out. A lost render node shows only what the coordinator node
measured of it. The words of the lines are these:

- `films`: each render node sends what it rendered to the coordinator node
  from time to time, as a **partial film**. The line gives how many it sent,
  their bytes, and the bytes per second over the render's time. After `every`
  comes how often it sent one, as measured: the render's time over the count
  of films. A lost render node has neither of these two. After `target` comes
  how often the coordinator node asked for one: the mean of the **film
  intervals** that it chose (see [Clusters](#clusters)). The two differ. A film
  goes early when a device runs out of passes. And the many short intervals at
  the start of a run make the target smaller than the time that later films
  took. Last comes the coordinator node's time for each film. The product's own
  `films` line counts the films of all the render nodes.
- `learning`, and the `Guiding` block under the frame's phases: a guided
  frame's learning phase (see [Path guiding](#path-guiding)). Its time is not
  in the render's, so the passes per second of a guided frame compare with
  those of an unguided one. The block says who traced the small images, how
  long, and how many passes over every round and camera; how long the
  training took, its rounds and its samples; and the field's regions, its
  bytes, and the render nodes it went to. An unguided frame has one line,
  with the reason: `Guiding: off, umbra:pathGuiding is off`. A run's
  totals add a `learning` line, and say how many frames were guided:
  `guided: 23 of 24 frames`.
- `film wait`: the time that the render node's devices waited for passes,
  with none at hand, while a partial film of theirs was being sent.
- `load`, `sync` and `commit`: the three steps before the render. The render
  node loads the stage. It converts the prims that changed into its own form,
  which is the sync. Then each device copies them into its memory, which is
  the commit.
- `compile`: the time the render node's GPUs took to compile their programs,
  before its first frame. It shows only when OptiX's cache did not hold them
  (see [Clusters](#clusters)). The run's totals add up the compiles of its
  render nodes.
- `load IO` and `write IO`: the time blocked on reads and writes, and the bytes
  they moved. The time is the larger of what Linux measures and what umbra
  samples itself on some mounts (see [Sampled
  waits](diagnostics.md#sampled-waits)). A major fault is a part of a file that
  the program needed in memory and that had to come from the disk. When the
  machine has network mounts (NFS or SMB) that moved bytes, the line ends with
  them: `1.2 GiB read from network mounts, 4 MiB written to network mounts`.
  They are the machine's, so another process's bytes on the same mounts count
  too. A line may also end with a rate: the bytes moved over the time blocked.
- `prims`: the prims synced of each type, each with its work summed over the
  threads that work at once. A type with no prim synced is left out.
- `peak RSS`: the most memory that the process has held since it started. RSS
  is the memory of a process that is in RAM.
- `memory`: the render node's RSS as its devices commit the frame. Then come
  the host copies, the converted prims that wait for the devices. The
  uncounted bytes are the rest: the RSS less the host copies and what the CPU
  devices hold. The stage and umbra's libraries take them. The memory of a
  GPU is not in the RSS. The line below gives the host copies by kind.
- `held`: the bytes that a device holds, by kind. The kinds are those of the
  host copies, then `textures`, `structures`, `films` and `paths`. The
  structures sort the triangles into boxes, so that a device finds what a ray
  meets without a look at each triangle. A kind of no bytes is left out. A
  device takes the memory of its film and paths as it first renders, so they
  show from the second frame on.
- `TLAS`: the structure over all the objects of the scene, which the device
  makes again for each frame.
- `rays`: a ray is one straight piece of a path of light. The line gives the
  rays traced, how many for each sample, and how many per second of the
  device's busy time. Then comes the share of each kind: from the camera,
  after a bounce off a surface, and toward a light (`shadow`). More rays per
  sample mean longer paths.
- `waiting`: the time that the device had no pass to render.

Two more lines show only when there is something to say. Here umbra wrote a
checkpoint, and the GPU got too hot:

```text
  checkpoints: 1 in 4.00 s, blocked 3.00 s, 0 major faults, 0 B read, 256 MiB written, 89.5 MB/s while blocked
...
  Device gpu0 (gpu): fits
    throttled: 5.00 s, thermal
```

- `checkpoints`: the files from which the run can go on after it stops (see
  [Resuming a render](#resuming-a-render)). The coordinator node writes one
  every 15 minutes, while the render goes on. The line comes after the frame's
  times. It gives how many it finished since the report of the frame before,
  the time that took, and their IO, as `write IO` does. They do not hold up the
  render, so a slow one tells of a slow disk, and seldom explains a slow frame.
  The checkpoint that a run writes as it suspends or fails is in no stats file,
  so it does not show.
- `throttled`, under a device: how long the device ran slower than it could,
  and what slowed it down longest. `thermal` says that it was too hot, and
  `power` that it reached its power limit. The `throttled` of the `system` line
  is something else: the time that a CPU limit stopped the render node.

On a terminal, the figures that say something waited or went wrong are drawn
in reverse video, so that the eye finds them first. Here `[...]` stands for
it:

```text
  Device gpu0 (gpu): fits
    waiting: [3.00 s (30%)]
```

[The marks of `umbra stats`](diagnostics.md#the-marks-of-umbra-stats) lists the
figures, and says when each is marked. Through a pipe or into a file, the text
has no marks.

A rate over no time is left out. [Reporting a render's
figures](diagnostics.md#reporting-a-renders-figures) says exactly what each
figure means.

Several frames show their totals by phase, and the runs not completed. Then
they show how the times of the frames spread:

- The median is the time in the middle: half the frames took less.
- The 95th percentile is the time that 95 of 100 frames do not exceed.
- A row of blocks, a sparkline, draws the times, one column per frame.
- The frames that took over 1.5 times the median are named, the first eight
  of them.
- The frames to look at are named, one line per frame with all its findings.
  The findings follow.

The times of the renders alone follow the same way. Then come the slowest
frame, the largest peak memory of the coordinator node, and the IO summed
over the frames: the loads, the writes, the checkpoints when there are any, and
the bytes received in films. The hints end the text:

```text
Run: shot010.usda, /Render/final, umbra 0.5.0 (a1b2c3d4e5f6, Release)
Frames 1 to 48: 48 frames in 51.98 s
  render: 51.30 s (99%), 1.07 s per frame
  write: 582 ms (1%), 12 ms per frame
  rays: 9.7G, 3.6 per sample, 189.1 Mrays/s
  frame time: median 1.08 s, 95th percentile 1.15 s, 836 ms to 1.18 s
    ▃▆▆▆▇▆▆▆▆▆▇██▇▆▇▇▆▆▆▇▇▆▆▆▆▆▆▆▆▆▆▆▇▇▇▇█▇▇▇▆▆▆▅▆█▁
  render time: median 1.07 s, 95th percentile 1.14 s, 826 ms to 1.17 s
    ▁▆▅▅▆▅▅▅▅▆▅▇█▆▆▅▇▆▆▅▅▇▆▅▆▅▅▆▆▆▅▅▅▆▆▆▆▇▆▆▆▆▆▆▆▆▆█
  frames over 1.5× the median: none
  frames to look at: 4 of 48
    frame 7    black in beauty.exr
    frame 15   2.6× brighter than its neighbors in beauty.exr
    frame 21   1,204 samples dropped as NaN or infinite (most on gpu1)
    frame 22   gpu0 sat out; 30 samples dropped as NaN or infinite (most on cpu0)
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

A frame can be wrong and still be written with success. The frames to look at
are those with one of these findings:

- *black*: every pixel of a product's `color` is 0. The line names the black
  products, or says only `black` when every product with a count is black. A
  product whose report has no count is never black;
- *almost black*: at least 1 pixel of a product's `color` holds light, and
  fewer than 1% do, as when a light is switched off and only a reflection is
  left. The line gives the share of the pixels lit, as `almost black in
  beauty.exr (0.3% of pixels lit)`, or says only `almost black` when every
  product with a count is almost black;
- *a jump of brightness*: the mean luminance of a product's `color`, how bright
  it looks on average, is at least 2 times that of the same product in both
  the frame before and the frame after, or at most half of it in both. The
  line gives the smaller of the two factors, as `2.6× brighter than its
  neighbors in beauty.exr` or `3.1× darker`. A change that lasts, as at a cut,
  differs from one neighbor only, so it is no jump. The first and the last
  frame are never judged, nor a frame next to one that is missing, nor a frame
  whose report or whose neighbor's has no mean luminance;
- *sat out*: a device sat the frame out, as its memory was too small for it;
- *samples dropped*: the devices dropped at least one sample as not a number or
  infinite. The line gives the total, and the device that dropped the most.
  When most frames drop some, as when a shader gives not a number in a few
  pixels of every frame, a line under the heading gives the median, `most
  frames drop samples: median 12 per frame`, and only a frame that drops 10
  times the median or more is named for it.

The thresholds are fixed. A device is named alone when the frame has one
render node, and after its render node's host, as `render-02 gpu0`, when it
has several. The first 20 frames are named, and a last line counts the rest:
`and 4 more frames`. A run with no finding shows `frames to look at: none`. A
frame's detail shows its findings on a line `look at`, under its phases. There
a frame stands alone: it has no neighbors to jump from, and its dropped samples
are named whatever the run's median. A finding is a warning: only you know
whether a black frame is a fault or the shot, so the exit status of
`umbra stats` stays the same.

When `umbra denoise` has denoised frames, a section of the denoise follows the
frames, from `stats.denoise.json` (see [Denoising the
frames](#denoising-the-frames)). Each line gives a product, its frames
denoised and how many of them were not finished, the time of their denoise
summed, and the kinds of device:

```text
Denoise
  /Render/beauty: 48 frames, all finished, 1 min 55 s, cpu
```

With `--frame`, the section shows the entries of that frame, one line per
product: the time, the device, and whether the frame was finished. `--node` and
`--compare` leave the section out. A settings' directory without the file has
no section.

When `umbra encode` has made movies of the frames, a section of the movies
ends the text, from `stats.encode.json` (see [The figures of the
movies](#the-figures-of-the-movies)). Each line gives a movie's name, the layer
that it shows, its frames and how many of them are not finished, the size of
its file and the time of its encode:

```text
Movies
  shot010-beauty.mp4: umbraDenoise, 48 frames from 1 to 48, all finished, 21.4 MiB, 1 min 12 s
```

The section shows after one frame too, unless `--frame` chooses it, since a
movie is of many frames. `--node` and `--compare` leave it out too. A settings'
directory without the file has no section.

The text shows each kind of hint once: the hint of the slowest frame that has
it. Its last line counts the frames that have one of that kind. A frame's
detail shows each kind once too. Every hint is in `--json`.

In a sparkline, the lowest block, ▁, is the shortest time of the row, and the
highest, █, the longest. So two times that are close may look far apart: read
the times on the line above it. With more than 64 frames, a column stands for
several consecutive frames, and shows the longest time among them. Each
frame's time is in `--json`.

`--frame` takes a frame's time code, such as `12.5` or `100000`, or `default`
for a run of the default time. `--node` takes a render node's number, and needs
one frame. It leaves out the checkpoints, which the coordinator node writes.

`--json` writes one JSON object. `frames` holds the reports of the files as
they are, each with a member `findings`: an array with one object per finding of
the frame, empty when it has none. Each object names its `kind`, and its
figures:

- `{"kind": "black", "product": "beauty.exr"}`, one per black product;
- `{"kind": "almost_black", "product": "beauty.exr", "lit_fraction": 0.003}`,
  one per almost black product, with the share of its pixels lit;
- `{"kind": "brightness_jump", "product": "beauty.exr", "direction":
  "brighter", "factor": 2.6}`, one per product that jumps, `"darker"` when it
  is darker;
- `{"kind": "sat_out", "host": "render-01", "device": "gpu0"}`, one per device
  that sat the frame out;
- `{"kind": "dropped_samples", "samples": 1204, "most": {"host": "render-01",
  "device": "gpu1", "samples": 1180}}`, with the total and the device that
  dropped the most.

`totals` holds these figures over the frames, without those that no
frame has:

- the number of `frames`;
- the times, summed: `seconds`, `render_seconds` and `write_seconds`;
- the rays, summed: `rays_camera`, `rays_bounce` and `rays_shadow`;
- the largest `peak_rss_bytes`;
- the IO, summed: `load_blocked_seconds`, `load_read_bytes`,
  `load_written_bytes`, `load_network_read_bytes` and
  `load_network_written_bytes`, the same five with `write_`, and
  `received_bytes`;
- `dropped_samples_median`, the median of the samples that the frames dropped.

`encode` follows them when the settings' directory holds `stats.encode.json`:
the file's `movies`, each entry under its movie's name. Like the section of the
movies, it is left out with `--frame`. `denoise` follows when the settings'
directory holds `stats.denoise.json`: the file's `frames`, the array of its
entries, or with `--frame` the entries of that frame alone.

`umbra stats` works while a run is still rendering, and shows the frames that
are finished. It uses no device. Without `--render-settings`, it reads the
name of the render settings from the scene, without its payloads.

It fails with exit status 1 for a scene it cannot read, such as a run
directory or a stats file given in the scene's place. It fails with a usage
error (exit status 2) in these cases:

- the settings have no run. The error names the `umbra render` command that
  makes one;
- the runs have no stats file;
- a file is not JSON, or another build of umbra wrote it in a form that this
  one does not know. This holds for `stats.encode.json` and
  `stats.denoise.json` too;
- the runs lack the frame or the render node you ask for.

### Comparing two runs

Did a change make the render faster or slower, and in which phase? To know,
render the scene before and after it, and compare. The runs from before are
the **base**. Three options say where the base is: `--compare` gives its
scene, `--compare-render-settings` its render settings, and `--compare-root`
its root. Each is by default that of the runs themselves, and any one of them
asks for a comparison:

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
  base: umbra 0.5.0 (a1b2c3d4e5f6, Release)
  new: umbra 0.6.0 (0fcdbdb02ceb, Release)
Frame 1001: 27.80 s (was 31.20 s, −11%)
  render: 26.70 s (was 30.10 s, −11%) *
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

**One frame.** Frames are matched by their time code. When the two runs share
one frame, or `--frame` chooses one, the comparison shows that frame in
detail:

- Its sync and its commit are those of the slowest render node.
- Devices are matched by their name, since the machines may differ between
  the runs. One entry adds up all the devices of one name, such as the `cpu0`
  of each render node, with their waits. Its passes per second and its rays
  per second are both sums. So a run on two equal render nodes shows twice the
  rates of a run on one.
- A device's `rate` is its passes per second. Its `rays` line compares the
  rays it traced, the rays per sample, and the rays per second. As many rays
  per sample at a higher rate mean a faster device, or more devices of that
  name. More rays per sample mean that the scene has longer paths.
- A device that heat or a power cap slowed down in either run has a line with
  the time and the reason: `throttled: 5.00 s, thermal (was 0 ms)`. Devices of
  one name add up their times, and give each reason once:
  `7.00 s, thermal and power`. The time is `unknown` when a device cannot tell and no other of its
  name was slowed down. With one that was, the line gives the time that is
  known.
- A device that only one of the runs has is named, with that run, and without
  its figures.

**Several frames.** The comparison shows the totals of the frames that both
runs hold, with the mean per frame: render, write, sync and commit.
Then come the rays, the slowest frame, the largest peak memory of the
coordinator node, the IO, and a line per frame. The frames that only one of
the runs has are named last. Three or more consecutive frames make a range,
as in `frames 25 to 30`.

**What counts as a change.** A `*` marks a phase that took a second or more
in either run, and whose time changed by more than 5%. Over several frames,
the mean time per frame decides. A smaller change says little, since the same
render never takes exactly the same time twice.

The IO lines compare the time blocked and the bytes of the loads and of the
writes, and the bytes received in films. Each is summed over the render nodes
and the products. A figure that either run lacks, or that is zero in both, is
left out. The checkpoints have no line: their number follows how long a run
lasts, and not how fast it is. A base of another scene or of other render
settings is named beside its build, with a warning, and the comparison goes on.
When the two builds are of different types, such as Debug and Release, a warning
names both types: a Debug build renders many times slower, whatever the scene.

`--json` writes one JSON object:

- `base` and `new` hold the `run` of each, as its reports name it, and its
  totals, as `--json` alone gives them;
- `frames` holds the figures of each frame in both runs;
- `only_in_base` and `only_in_new` give the time codes of the frames that one
  run alone holds.

`--compare` takes no `--node`. Two runs that share no frame are a usage
error (exit status 2).

## Watching a render

umbra can show its frames in [tev](https://github.com/Tom94/tev), a viewer of
images, as they render. tev shows the whole image from the first samples on,
with noise that fades as more samples come in. Start tev first, then render
with `--display=tev`:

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

The first image of a guided frame is its small image, the one that the
learning phase rendered at 1 pixel in 16 (see [Path guiding](#path-guiding)),
enlarged to the size of the product: each of its pixels covers 4 × 4 pixels.
It shows the whole frame, blocky and noisy, before any pass of the frame's own
image. Each product shows the small image of its camera, in its color vars
alone; the other vars stay black until the frame's own pixels arrive. The
small image is shown after each round of the learning phase, with less noise
each time. The frame's own pixels then replace it as they arrive, and
none of it is left once every pixel has its samples. A frame without guiding
has no such image, and a run without `--display` keeps no pixel of it.

Each render node sends what it has rendered to the coordinator node from time
to time, as a partial film. tev shows the image anew each time one arrives.
The image is the mean of the samples that have arrived so far. On one
machine, it changes about once per second. On a cluster, it changes as often
as the render nodes send their partial films (see [Clusters](#clusters)). The
OpenEXR files are written as usual.

A URL names a tev that listens elsewhere: `--display=tev://<host>` or
`--display=tev://<host>:<port>`. The port is 14158 when it is left out. An
IPv6 host goes in brackets, as in any URL: `--display=tev://[::1]` or
`--display=tev://[::1]:9000`. Start tev with that address:

```sh
tev --hostname=127.0.0.1:9000 </dev/null &
umbra render scene.usda --display=tev://127.0.0.1:9000
```

A program in a container has a network of its own. umbra in a Podman
container reaches a tev on the machine outside, the host, as
`--display=tev://host.containers.internal`. Start tev on the host first.

If tev refuses the connection, umbra reaches the host by an address that tev
does not listen on. Start tev with `--hostname=0.0.0.0:14158` then. It then
accepts any machine of the network (see
[docs/security.md](../../docs/security.md)).

umbra may fail to reach tev, or tev may stop answering for a second. umbra
then warns once and keeps rendering without showing the frames.

## Suspending and cancelling a render

A render may take hours. You may need the machine for something else before it
ends, or see that the image is wrong. umbra stops in two ways:

- **Suspend** keeps the work. umbra saves the frame it is on to a file, the
  checkpoint. The same command, typed again, goes on from there.
- **Cancel** stops at once, and gives up what rendered since the last
  checkpoint. umbra asks before it cancels.

Signals ask for both. A signal is a message that Linux sends to a process.
Some keys send one: Ctrl-C sends SIGINT, and Ctrl-Z sends SIGTSTP.
`kill <pid>` sends SIGTERM. While a run renders, each signal does this:

| Signal | The run is | What happens | Exit status |
| --- | --- | --- | --- |
| SIGTERM, SIGTSTP (Ctrl-Z) | suspended | umbra finishes the work its devices hold, and writes the frame in progress to its checkpoint. It then writes the images of that frame, from the samples rendered so far. A line then says the run is suspended, and that running the same command again resumes it. umbra has exited, so there is no `fg`. | 75 |
| A first SIGINT (Ctrl-C) | still running | Nothing is cancelled. For 5 seconds, the progress line ends with a countdown, `\| Ctrl-C again within 3 s to cancel`. When stderr is not a terminal, one log line says the same. After the 5 seconds, the progress line is as before. A later Ctrl-C asks again. | |
| A second SIGINT (Ctrl-C) within 5 seconds | cancelled | Nothing more of the frame in progress is written, and nothing is deleted. The same command goes on from the last checkpoint, if there is one. | 130 |
| SIGINT, SIGTERM or SIGTSTP while it suspends or cancels | unchanged | Nothing happens. Each signal says `already suspending; Ctrl-\ ends at once`, or `already cancelling; Ctrl-\ ends at once`. A Ctrl-C does not turn a suspend into a cancel. | |
| SIGQUIT (Ctrl-\\) | ended at once | umbra writes what its threads are doing and dies, without waiting for the render nodes (see [Where umbra is working](diagnostics.md#where-umbra-is-working)). The last periodic checkpoint stays. | 131 |

Three moments differ:

- Until the run directory is ready, a signal ends umbra as it ends any
  program, and nothing is written.
- While the scene opens, umbra asks for the second Ctrl-C in the same way. But
  it stops only once the scene is open. On a terminal, there is no progress line
  yet, so the countdown stands on a line of its own.
- Once the last frame has rendered, umbra writes its files and completes. A
  Ctrl-C changes nothing.

The images of the frames that finished stay, whatever the signal. Only the
coordinator node acts on these signals. The render node that `umbra render`
starts ignores Ctrl-C and Ctrl-Z, and Ctrl-\ ends both processes. The
coordinator node writes the report of its threads first, and its render node
writes its own after it.

**The images of a suspended frame.** They have the names of the final images,
and more noise. They show how far the frame is, and the run replaces them when
it goes on. A product that has no samples yet gets no image. If an image cannot
be written, umbra warns, and the run is suspended all the same.

**The checkpoint.** While a frame renders, umbra writes it to the file
`checkpoint.<frame>` in the run directory every 15 minutes. The frame is
numbered as in `stats.<frame>.json`. So a run that crashes, or a machine that
stops, does not lose hours of work. It loses the samples since the last
checkpoint. That is 15 minutes of work, or a little more, since umbra may have
to wait for the disk before it writes. The frames that finished are safe.

A run that crashes before its first checkpoint has nothing to resume from. If
its run directory holds files, remove it and render again. umbra deletes the
checkpoint of a frame once the frame is finished and another unfinished frame
has one, or once the run completes. A run that fails keeps its checkpoints.

A power cut spoils no image. umbra waits until the disk has an image before it
gives the image its name. A checkpoint is written only once the disk has what
the run made of the frame before, so the frames that a resumed run skips are
all there.

The checkpoint is one OpenEXR file of several parts, each an image. Its name
has no `.exr`, so that `*.exr` lists only the run's images. It holds these
parts:

- one part per render var of each product of the frame. The part
  is named `<product>/<var>`, such as `0/color`. The product is its place in
  the render settings, from 0. The part holds the means of the samples
  rendered so far, as 32-bit floats;
- one part per product with the number of samples of each pixel
  (`0/umbra:samples`).

```sh
oiiotool --info -v output/scene/final/1-24/checkpoint.0007    # its parts and their headers
```

Each part has a header, a list of named values. These say what the part
holds:

- `umbra:frame`, `umbra:product`, `umbra:file` and `umbra:var`: the frame,
  the product, its file, and the var;
- `umbra:resolution`: the size of the product's image;
- `umbra:samplesPerPixel`: the samples per pixel that the product asks for;
- `umbra:passes`: the fewest passes that a pixel holds;
- `umbra:zonePasses`: how many passes each zone holds, one line for each zone,
  a run of image tiles numbered as the image tile order numbers them.
  `0 510: 48` means the first 48 passes of the image tiles 0 to 509;
- `umbra:value`, on a part that holds light, such as `color`'s. It says
  `CIE XYZ`: the part's R, G and B channels then hold the three numbers of
  CIE XYZ, a standard way to write a color, and not red, green and blue.

These say which run the checkpoint belongs to:

- `umbra:version` and `umbra:commit`: the build of umbra;
- `umbra:scene` and `umbra:settings`: the scene and its render settings;
- `umbra:layers`: each layer of the stage, with its SHA-1, a short number
  computed from the content of the file. When the file changes, so does the
  number;
- `umbra:colorConfig`: the color configuration, with its SHA-1 and where it was
  read from: the value of `$OCIO`, or the name of the built-in one.

umbra writes a new checkpoint beside the last one, and renames it over the
last once it is on the disk. A crash while it writes thus leaves the last
checkpoint whole. No device waits for the checkpoint. umbra warns when one
takes more than 5% of the 15 minutes, which is 45 seconds. The disk of the
run directory is then slow for the size of the frame.

On a cluster, the checkpoint holds what every render node has sent to the
coordinator node (see [Clusters](#clusters)). What a render node has rendered
and not sent yet is not in it. When the run suspends, each render node sends
what it has, and then looks for the next coordinator node, as at the end of
any run.

## Resuming a render

A run that stopped early left a checkpoint in its run directory, unless it had
not written one yet. To go on, run the command that started it again. The path
of the run directory comes from the scene, the settings and the frames, so the
command finds the same directory, and the checkpoint in it:

```sh
umbra render scene.usda --render-settings=final   # suspended: exit 75
umbra render scene.usda --render-settings=final   # renders the rest
```

Before it renders, the run says that it resumes. The line names the run
directory and the first frame it goes on with. It says how many passes of each
of that frame's products the checkpoint holds:

```text
Resuming the run in 'output/scene/final/1-24' from its checkpoint, at frame 7, which holds 412 of the 1024 passes of output/scene/final/1-24/beauty.0007.exr
```

The resumed run does this:

1. It skips the frames that are finished: those with the images of all their
   products, and no checkpoint.
2. It goes on with each frame that has a checkpoint, from the samples that the
   checkpoint holds. It renders only those that are missing, and replaces the
   images. The progress line starts at the checkpoint's percentage. Its rate and
   its ETA come only from the samples that this run renders.
3. It renders the other frames from their first sample.

It takes the frames in order, whichever of the three each one needs.

A run may fail to write an image, on a disk that is full or a network mount
that is gone. It then stops at once with the error of the write, and keeps
the frame in its checkpoint. Once the disk has room, the same command goes on
with that frame.

The images are those of a run that never stopped, but for rounding in the
last digits. The resumed run writes the stats file of each frame it renders,
and replaces that of a frame it goes on with. The render nodes, their devices,
their number and the cluster may differ from the first run's. Only the kind of
device stays the same. Each task of a render farm resumes on its own, in its own
run directory.

The samples in a checkpoint show the scene as it was. If the scene has
changed since, the rest of the samples would show another scene, and the
image would mix the two. So umbra resumes only the same run. It refuses with
a usage error, and names what changed, when one of these is not as in every
checkpoint of the run directory:

- umbra's version or commit;
- the scene's file. Another path may name the same file: from another
  directory, by its absolute path, or through a symlinked directory. A file
  of the same name elsewhere is another scene;
- the RenderSettings prim;
- the kind of device, CPU or GPU. The error names both kinds, and the
  `--devices` that resumes the run;
- a layer of the stage: changed, added or removed;
- the color configuration that `$OCIO` names, or the built-in one without
  `$OCIO`: its content, or the value of `$OCIO`. The same configuration at
  another path counts as a change;
- the frames. They are part of the run directory's name, so this happens
  only when someone renamed or copied the directory.

No option overrides the refusal, and umbra keeps the checkpoints. The error
says to remove the run directory to render again.

umbra does not notice every change. It does not look at the textures, nor at
the files that the color configuration names, such as tables of colors. If you
change one of them, remove the run directory yourself, and render again.

## Running umbra on a farm

A render farm is many machines that share out a queue of jobs. A program, the
scheduler, starts each job on a machine and watches it. It runs `umbra
render` as it runs any other job, and talks to umbra through signals and the
exit status. umbra has no time limit of its own. The scheduler decides how
long a job may run, and ends it with SIGTERM.

- **SIGTERM suspends.** umbra writes the frame in progress to its
  checkpoint, and its images so far, and exits with 75 (see
  [Suspending and cancelling a render](#suspending-and-cancelling-a-render)).
  Running the same command again resumes the run. It may resume on this
  machine or on another that sees the same `--root` (see
  [Resuming a render](#resuming-a-render)).
- **Give it time to stop.** A scheduler sends SIGTERM, waits, and then kills
  the job with SIGKILL, which no program can answer. Leave the run time to
  finish between the two. Its devices finish the work they hold. The
  coordinator node gathers what the render nodes rendered, and writes the
  checkpoint and the images. The line that starts with `Suspended:` says this is
  done. A run killed before then resumes from its last periodic checkpoint.
  umbra waits at most 15 seconds for a render node that sends nothing of what
  it rendered. It warns of that render node after 5 seconds, then goes on
  without it. So leave the run those 15 seconds, and the time to write the
  checkpoint and the images. When the render node that hangs is the one that
  `umbra render` started on its own machine, umbra takes up to 10 seconds
  more to end it and exit. The checkpoint is written before that.
- **The exit status says what to do next** (see
  [Exit status](#exit-status) for every status):

  | Status | The job |
  | --- | --- |
  | 0 | completed |
  | 3 | stopped at the pass of `--to-pass`, with frames left to finish. A job without that option never ends so |
  | 75 | suspended: requeue it, with the same command |
  | 1 | failed: it may be retried |
  | 2 | a usage error: a retry fails the same way |
  | 130 | cancelled |

- **Each frame's figures** are in `stats.<frame>.json` in the run
  directory (see [Reporting a render's figures](diagnostics.md#reporting-a-renders-figures)).
- **`umbra encode` runs as a job too.** Its name for each movie never
  changes, `--dry-run` checks it before it is queued, and SIGTERM stops it
  with 75. A job that goes on gives `--overwrite`, and encodes every movie
  again (see [Stopping an encode](#stopping-an-encode)).
- **`umbra denoise` runs as a job too.** `--dry-run` checks it before it is
  queued, and SIGTERM stops it with 75, once the frame in progress is
  written. A job that goes on runs the same command, which skips the frames
  already denoised (see [Stopping a denoise](#stopping-a-denoise)).

penumbra, umbra's own render farm manager, runs umbra this way (see
[its manual](../penumbra/README.md)). Without a scheduler, the command
`timeout` limits a run's time the same way. `--preserve-status` makes
`timeout` exit with umbra's exit status rather than its own 124. Here umbra
has 8 hours, and then 10 minutes to stop:

```sh
timeout --preserve-status -s TERM -k 10m 8h umbra render scene.usda   # exit 75
umbra render scene.usda                                               # the rest
```

## Clusters

Several machines can render one image together, and finish it sooner. They
form a cluster, one coordinator node and the render nodes that render for it:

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
every machine, on a file system they share. The scene's files do not travel
between umbra's processes. Only the numbers of the passes to render, and what
was rendered, do.

The images would be wrong if two machines rendered two versions of the scene.
So the coordinator node refuses a render node whose layers or whose `$OCIO`
color configuration differ from its own, and says what differs. It does not
compare the textures. A render node that cannot open the scene leaves, and
says why.

The render nodes need no address to find the coordinator node. It announces
its cluster to all the machines of the local network, by multicast DNS. The
announcement is a DNS-SD service, such as `studio._umbra._tcp.local`, with
the port on which it waits for its render nodes. Before it announces the
name, it asks the network whether another machine has it. If one does, the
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
Joined render-01 (192.168.1.7:41234) as render node 2
Render node 2 (render-02) joined the run of /mnt/projects/shot010/shot010.usda
The run of render-01 (192.168.1.7:41234) ended
The coordinator node of cluster 'studio' on render-01 (192.168.1.7:41234) withdrew its announcement
```

A render node renders on every NUMA node of its machine, or on the devices
that `--devices` asks for, as `umbra render` does (see [Choosing the
devices](#choosing-the-devices)). `umbra join` refuses `none`, which would
leave it nothing to render on:

```sh
umbra join --cluster=studio --devices=cpu0,cpu1
```

So a render node has CPUs or GPUs, and it takes part only in the runs of its
kind. When it finds a run of the other kind, it says so, and opens no scene. It
then waits for the next run. The coordinator node says so too, and does not
count the render node as lost:

```text
Taking no part in the run: the run renders on CPU devices, and this render node has GPU devices
```

To offer both kinds of device of one machine, start two render nodes with the
same cluster name:

```sh
umbra join --cluster=studio --devices=all,cpu &
umbra join --cluster=studio --devices=all,gpu &
```

A render node may join at any time. It opens the scene, which may take
minutes while the others render on. It then renders the frame in progress
and the frames after it. The coordinator node says when each render node
joins, with its devices:

```text
Render node 2 (render-02) joined, with 2 devices
```

When a render node needs 30 s or more to open the scene, the coordinator node
warns of it. It warns again after 1 min, 2 min, 4 min and so on, until the
render node joins:

```text
warning: render node 2 (render-02) is still opening the stage after 30.00 s
```

The scene may be large, or its files may come from a slow disk or network. Or
the render node may hang, for example on a file that never answers. The
coordinator node cannot tell the two apart. So it goes on waiting, and gives up
on nobody for this. The render node that `umbra render` starts on its own
machine is no exception.

To see where the render node hangs, send SIGUSR1 to its process, on its machine
(see [Where umbra is working](diagnostics.md#where-umbra-is-working)). If an
`umbra join` hangs there, end it with two Ctrl-C or two SIGTERM. At the first,
it still waits for the scene to open. When other render nodes are in the run,
they render on without it.

Each render node asks the coordinator node for sample passes as its devices
need them. From time to time, it sends back what they rendered, as a
**partial film**: for each pixel, the mean of the samples that it rendered
since the last one. How often the coordinator node asks for one is the render
node's **film interval**.

The interval is a choice between two costs. With a short one, the images in
tev and the checkpoint follow the render closely. But the coordinator node
spends time on each partial film, and with many render nodes it could do
nothing else. So the coordinator node chooses the interval of each render
node as the run goes. It takes the shortest that keeps the partial films of
all the render nodes within a tenth of its time. The interval stays between
one second and a minute.

It starts at one second. The coordinator node measures what each partial film
costs it, the network included. For example:

- 4 render nodes, whose partial films cost 0.3 s each. A film from each costs
  4 × 0.3 = 1.2 s. A tenth of the time is 1.2 s in every 12 s, so each sends
  one every 12 s.
- Partial films of a few milliseconds, as on one machine: each render node
  sends one every second.

Each frame's stats file reports the mean film interval that the coordinator
node chose for each render node. That is a target: a film goes early when a
device runs out of passes. `umbra stats` shows it next to how often the films
came (see [Reading a run's figures](#reading-a-runs-figures)). A cluster whose
partial films would need more than a minute ends with the `film-interval` hint
(see
[Hints at the end of a run](diagnostics.md#hints-at-the-end-of-a-run)).

The coordinator node joins the partial films of each product into one image,
then writes it. The images are those one machine renders, but
for rounding in the last digits. You may also start `umbra join` on the
coordinator node's own machine. It then connects without the network.

With `--devices=none,cpu` or `--devices=none,gpu`, the coordinator node starts
no render node of its own. It renders with the render nodes of that kind that
join it alone. Without `--cluster`, none can join, so it is an error:

```sh
umbra render scene.usda --cluster=studio --devices=none,gpu
```

Such a run fails for a stage that turns path guiding on, since only the
coordinator node's own render node learns (see
[Path guiding](#path-guiding)).

The coordinator node gives up on a render node in these cases:

- the render node sends it nothing for 5 s;
- a send to the render node makes no progress for 5 s;
- the render node's connection closes;
- the run suspends, and the render node sends nothing of what it rendered
  for 15 s. The coordinator node warns of it after 5 s.

A render node that is slow to render still sends a sign of life every second,
so the coordinator node keeps it while the run renders. A suspend does not
wait for it beyond those 15 s, since a render node whose device hangs sends
that sign of life too. When the coordinator node gives up on one,
the run goes on without it. The sample passes that the render node had not
sent back go to the others. The image thus still gets every sample, and none
twice:

```text
warning: Lost render node 2 (render-02): its connection closed
```

A render node whose coordinator node is gone gives up on the run. It frees
its devices and searches again. When it finds a coordinator node and cannot
connect, it tries again after a second, and then waits twice as long each
time, 30 seconds at most.

A run may lose its last render node. Without `--cluster`, the run writes the
checkpoint of its frame and fails. Run it again to resume it. With `--cluster`,
the coordinator node waits for another render node to join:

```text
Waiting for a render node to join
```

The coordinator node may become unable to take new connections, when the
sockets that it listens on fail. It warns of it once, and goes on with the
render nodes that are connected:

```text
No render node can join the run any more: the listener failed: <why>
```

Once the last of them is gone, the run writes the checkpoint of its frame and
fails, with or without `--cluster`. Run it again to resume it.

Ctrl-C or SIGTERM stops a render node that is rendering. The render node
leaves the run cleanly:

1. Its devices finish the batch each one holds.
2. It sends the coordinator node what it rendered.
3. The coordinator node hands out the rest again, so the image loses nothing.
4. The render node exits.

A render node that has not joined yet has nothing to send. It leaves at once,
unless it is opening the scene, which may take minutes. Then it leaves as soon
as the scene is open. A coordinator node that is busy or hangs may hold it for
5 seconds more.

A second Ctrl-C or SIGTERM, while it leaves, ends it at once.

A device may fail as it renders, or have too little memory for the scene. If
another device of the render node can go on, the failed device stops
rendering, and the others take its share. If none can, the render node leaves
the run, and the run goes on without it. A warning names the device and the
error.

A render node that is unable to go on with a run, for example because it cannot
open the scene, leaves it and then joins it again, after the same waits as when
it cannot connect. So it takes part again once the scene is back.

Every machine of a cluster runs the same build of umbra. A build is one
version, built from one commit, which `umbra version --build-options` shows.
The machines render the passes of one image, and two builds may compute a
pass differently. So a coordinator node and a render node of two builds
refuse each other when the render node connects. Each names both builds.

The render node then warns once, and ignores that coordinator node until
another takes its place, or until its announcement ends. The coordinator node
warns of each render node it refuses. This is the render node's warning:

```text
warning: Ignoring render-01 (192.168.1.7:41234): cannot join the coordinator node at 192.168.1.7:41234: the coordinator node is umbra 0.4.0 built from 8bf805a4c1e2d3f4a5b6c7d8e9f0a1b2c3d4e5f6 and this one is umbra 0.4.0 built from b3b881c0d1e2f3a4b5c6d7e8f9a0b1c2d3e4f5a6; every machine of a cluster runs the same build of umbra
```

**The cluster token.** Without more, any machine on the network can join your
cluster, and any can pretend to be its coordinator node. A cluster token
prevents both. It is a secret text that every machine of the cluster holds.
It has from 16 to 1024 printable characters, without spaces, such as the one
that `openssl rand -hex 32` prints. A machine reads it from one of two places:

- `UMBRA_CLUSTER_TOKEN`;
- a file named by `--cluster-token-file=<path>`, which only its owner can
  read (`chmod 600`).

A file that others can read is a usage error. So is giving both, and a token
that is too short or too long. The render node that `umbra render` starts has
the token of its coordinator node.

```sh
(umask 077 && openssl rand -hex 32 > "$HOME/.umbra-token")
umbra render scene.usda --cluster=studio --cluster-token-file="$HOME/.umbra-token"
umbra join --cluster=studio --cluster-token-file="$HOME/.umbra-token"
```

When a render node connects, it and the coordinator node each prove that they
hold the token, without sending it. The coordinator node refuses a render
node without the token or with another. A render node never renders for a
coordinator node that cannot prove it holds the token. When only one of the
two has a token, they refuse each other too. Each side says why. The render
node then ignores that coordinator node, as it ignores one of another build.
These are the coordinator node's warning and the render node's:

```text
warning: refused a connection from 192.168.1.9:51022: the render node's proof of the cluster token is wrong: it holds another token, or replayed an old answer
warning: Ignoring render-01 (192.168.1.7:41234): cannot join the coordinator node at 192.168.1.7:41234: the coordinator node refused this render node's cluster token: the two tokens differ
```

A cluster without a token is open to any machine on the network. Both
`umbra render --cluster` and `umbra join` warn of it when they start:

```text
warning: Cluster 'studio' has no cluster token: any machine that reaches this coordinator node can join it as a render node; set UMBRA_CLUSTER_TOKEN or --cluster-token-file on every machine of it, and keep it on a private network or VPN
```

The token proves who joins. It does not hide what the machines send each
other, such as the scene's path and the images, from others on the network.
Nor does it stop a machine between two others that changes what they send. On
a network you do not trust, connect the machines of the cluster by a VPN,
such as WireGuard or Tailscale, or by a network of their own.

**The network.** `--interface=<name>` limits a machine to one network
interface, for a machine on several networks. Both commands take it. It
limits the announcement, the search and the address that the coordinator node
listens on. By default, umbra uses every interface that can send to many
machines at once (IPv4 multicast). umbra uses only IPv4. The coordinator node
also listens on the loopback, for the render nodes of its own machine.

```sh
umbra render scene.usda --cluster=studio --interface=eth1
umbra join --cluster=studio --interface=eth1
```

The coordinator node listens for its render nodes on a TCP port the system
chooses, and announces that port. A firewall may let only known ports
through. `--port=<port>`, on `umbra render` with `--cluster`, chooses the
port, from 1 to 65535. A port already in use fails the run. The announcement
tells the render nodes the port, so `umbra join` takes no `--port`.

```sh
umbra render scene.usda --cluster=studio --port=7300
```

The announcement does not reach into a container's own network. So umbra in a
container takes part in a cluster only on the network of the machine outside,
with `--network host`. umbra names a render node after its host name. A
container has a name of its own, the start of its ID, unless it shares the
machine's, with `--uts host`:

```sh
podman run --rm --network host --uts host --userns=keep-id:uid=65532,gid=65532 \
  -v "$PWD:/work:z" ghcr.io/sergioffpc/umbra:latest join --cluster=studio
```

Any program that lists DNS-SD services sees the coordinator nodes on the
network. One example is `avahi-browse -r _umbra._tcp`. It shows the build of
each as `version=` and `commit=`. umbra needs no service of the system for
this, and works beside `avahi-daemon` when it runs. Nothing proves who sent an
announcement: any machine can see it, or announce the cluster's name first.

**The cluster map.** At the end of every run, on one machine or a cluster,
the coordinator node prints which render nodes, and which of their devices,
rendered most of the passes, and which are fastest:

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

The heading of a render node gives its number, its host name and its number
of devices. It says `lost` when the coordinator node gave up on it. One line
each gives:

- `passes`: its passes, their share of the run's, and its rate: its passes
  per second of the time it took part in the run.
- `compile`: the time its GPUs took to compile their programs, before its
  first frame. OptiX, NVIDIA's library that finds what a ray meets, compiles
  umbra's programs for each GPU and its driver as the render node joins, and
  keeps the result in a cache on the disk. A run that finds them there skips
  the compile, and has no such line. The cache is the directory that
  `OPTIX_CACHE_PATH` names, `/var/tmp/OptixCache_<user>` by default. A
  container that does not keep that directory compiles the programs on every
  run; penumbra keeps it for its tasks
  ([What an agent does on its
  host](../penumbra/README.md#what-an-agent-does-on-its-host)). The compile comes
  before the render node takes part in a frame, so its time is not in any
  frame's, and the rate does not count it. While it lasts, a line shows it:

  ```text
  Compiling the GPU programs of render node 1 (render-01): gpu0, 8.12 s, done.
  ```

- `per frame`: its mean sync and commit per frame.
- `peak RSS`: the most memory of the machine that its process held, and the
  most that one of its devices held. With a GPU, the first figure depends on
  OptiX. Compiling the programs adds hundreds of MiB to the peak, whatever the
  scene. So compare only runs that found them in the cache.
- `waiting`: its devices' time waiting for work.
- `a device sat out`: the frames that one of its devices did not render. A
  device sits out a frame when its memory is too small for the scene, or, for
  a GPU, when it fails as it renders. It then sits out every later frame too.

Then each device has a line: its passes, their share of the run's, its rate,
and its time waiting for work, in seconds and as a share of its time in the
run. A device that waits much got too few passes, or got them too slowly, to
keep it busy.

When a frame does not fit any device of any render node, no one can render
it. The run then fails, and the error names the frame.

The render nodes' percentages add up to 100%, up to rounding. Those of a
render node's devices add up to the render node's own. A lost render node
keeps the passes that it sent before it was lost. umbra does not know which
of its devices rendered the last of them. It shares them out as the figures
of the earlier frames say.

## Exit status

| Status | Meaning |
| --- | --- |
| 0 | Success. |
| 1 | Failure: umbra gave up, and said why on stderr as `fatal:`. Or `umbra check` found no device that fits the frames (see [Checking that a frame fits the devices](#checking-that-a-frame-fits-the-devices)). |
| 2 | Usage error: umbra cannot do what the command asks, and trying again fails the same way. The list below gives the cases. |
| 3 | A run with `--to-pass` whose frames all reached the pass, and some have passes left. The same command without `--to-pass` renders the rest (see [Reviewing a sequence before it is finished](#reviewing-a-sequence-before-it-is-finished)). |
| 75 | A run suspended by SIGTERM or SIGTSTP. Its frame in progress is in its checkpoint. Or an encode stopped by SIGTERM or SIGINT, whose complete movies stay (see [Stopping an encode](#stopping-an-encode)), or a denoise, whose finished frames keep their layer (see [Stopping a denoise](#stopping-a-denoise)). |
| 130 | A run cancelled by SIGINT, confirmed by a second SIGINT within 5 seconds. |
| 128 + signal | umbra crashed, and wrote a crash report on stderr (see [When umbra crashes](diagnostics.md#when-umbra-crashes)). As 131, umbra was ended by SIGQUIT (Ctrl-\\), after it wrote what its threads were doing (see [Where umbra is working](diagnostics.md#where-umbra-is-working)). |

These are usage errors:

- an unknown command or option, or a bad value;
- a `--render-settings` name that no RenderSettings prim has, or that several
  have, or a scene and command line that name no render settings;
- a run of several frames with a product that has no frame token, or that two
  of the frames would write to the same file;
- a run directory that holds files and no checkpoint (see
  [Where a render writes](#where-a-render-writes));
- a checkpoint of a run that changed, or that cannot be read (see
  [Resuming a render](#resuming-a-render));
- products or frames that `umbra denoise` refuses (see
  [Denoising the frames](#denoising-the-frames));
- runs, frames or a movie that `umbra encode` refuses (see
  [Making a movie](#making-a-movie)), or that `umbra stats` cannot show (see
  [Reading a run's figures](#reading-a-runs-figures));
- a bad `UMBRA_LOG` (see
  [Messages and logging](diagnostics.md#messages-and-logging));
- `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY` other than 1 (see
  [The environment umbra needs](#the-environment-umbra-needs));
- anything that `--dry-run` finds wrong (see
  [Checking a render without rendering it](#checking-a-render-without-rendering-it)
  [Checking an encode without encoding](#checking-an-encode-without-encoding)
  and [Checking a denoise without denoising](#checking-a-denoise-without-denoising)).
