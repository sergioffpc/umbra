# Umbra

[![CI](https://github.com/sergioffpc/umbra/actions/workflows/ci.yml/badge.svg?branch=develop)](https://github.com/sergioffpc/umbra/actions/workflows/ci.yml?query=branch%3Adevelop)
[![OpenSSF Scorecard](https://api.scorecard.dev/projects/github.com/sergioffpc/umbra/badge)](https://scorecard.dev/viewer/?uri=github.com/sergioffpc/umbra)
[![OpenSSF Best Practices](https://www.bestpractices.dev/projects/17332/badge)](https://www.bestpractices.dev/projects/17332)
[![Release](https://img.shields.io/github/v/tag/sergioffpc/umbra?sort=semver&label=release)](https://github.com/sergioffpc/umbra/pkgs/container/umbra)
[![License](https://img.shields.io/github/license/sergioffpc/umbra)](LICENSE)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C?logo=cplusplus)](https://en.cppreference.com/w/cpp/23)
[![Conventional Commits](https://img.shields.io/badge/Conventional%20Commits-1.0.0-FE5196?logo=conventionalcommits&logoColor=white)](https://www.conventionalcommits.org/en/v1.0.0/)
[![Written with Claude](https://img.shields.io/badge/written%20with-Claude-D97757?logo=claude&logoColor=white)](#about-this-project)

Umbra is a physically based path tracer for USD scenes, run from the command
line. Give it a USD stage, and it renders the render products the stage's
render settings describe, frame by frame, writing each one as an OpenEXR
file with its color, albedo, normals, depth and denoised color. It renders
on every CPU and NVIDIA GPU of the machine at once, or on the ones you
choose, and you can watch the frames clear up, pass by pass, in
[tev](https://github.com/Tom94/tev). Its lights behave as real lights do:
every light lights everything, and the artistic controls USD offers (light
linking, diffuse and specular multipliers, …) are ignored, with a warning.

How umbra works inside is described in
[docs/architecture.md](docs/architecture.md).

## About this project

Umbra's code is written entirely by artificial intelligence, with
[Claude](https://claude.ai). The project explores what AI can do in building a
ray tracer, and it is a way to teach and learn how a ray tracer works and
which algorithms are the most recent. It does not compete with ray tracers
written by hand: the aim is to understand how a production-level ray tracer
works, applying my own ideas, without spending years developing it.

## Status

Umbra is pre-1.0 and under active development. It reads a scene, commits it
to its CPU and GPU devices and writes the render products, denoised color
included, but its integrator is a placeholder that shades no light: the
`depth` and `normal` render vars hold the scene's depth and normals, and
`color` and `albedo` the base color of what each camera ray meets first,
unlit: its material's (the diffuse color of a UsdPreviewSurface, the base
color of a standard or OpenPBR surface), or a light's color. A material
whose base color is textured or read from a primvar, such as
`displayColor`, shows 18% gray. **Until 1.0.0, any release
may break compatibility**: breaking changes bump the minor version.

## Install

Each release of Umbra is a container image, `ghcr.io/sergioffpc/umbra`,
tagged `X.Y.Z`, `X.Y`, `X` and `latest`. Each tag names a manifest list of
two platform images, and `docker run` and `podman run` pull the one of the
machine's architecture:

| Platform | CPUs | Devices |
| --- | --- | --- |
| `linux/amd64` | x86-64 with AVX2, FMA and BMI2 (`x86-64-v3`) | CPUs and NVIDIA GPUs |
| `linux/arm64` | Apple M2 and later, AWS Graviton4: built with `-mcpu=apple-m2` | CPUs only |

The arm64 image needs every feature of the Apple M2's cores: Apple M1, AWS
Graviton2 and Graviton3 and Ampere Altra lack some, and umbra stops on them
with a fatal error that names what is missing. It has no GPU module: CUDA is
not built for arm64, so `umbra devices` lists CPU devices only. Both images
run natively, never under emulation. The entrypoint is `umbra`, which runs as
user and group 65532 in `/work`, the directory to mount scenes and outputs
on:

```sh
docker run --rm -v "$PWD:/work" ghcr.io/sergioffpc/umbra:X.Y.Z devices
docker run --rm -v "$PWD:/work" ghcr.io/sergioffpc/umbra:X.Y.Z \
  render scene.usda
```

On amd64, with the NVIDIA Container Toolkit installed, `--gpus all` gives
the container the GPU and its driver:

```sh
docker run --rm --gpus all -v "$PWD:/work" ghcr.io/sergioffpc/umbra:X.Y.Z \
  render scene.usda --devices=gpu0
```

On a machine with several NUMA nodes, each CPU device keeps its memory on its
node by binding the memory policy of its threads, which Docker's default
seccomp profile allows only with `--cap-add SYS_NICE`. Without it, umbra
warns once per device and renders with its memory where the kernel places it.

### With Podman

On rootless Podman, the image's user, UID 65532, is one of your subordinate
UIDs on the host, so it cannot write to a directory of yours mounted on
`/work`. `--userns=keep-id:uid=65532,gid=65532` maps your own user to it
instead, and umbra's outputs belong to you:

```sh
podman run --rm --userns=keep-id:uid=65532,gid=65532 -v "$PWD:/work:z" \
  ghcr.io/sergioffpc/umbra:X.Y.Z render scene.usda
```

On SELinux hosts, `:z` relabels the mounted directory so the container can
read it: run the command from the directory of your scenes, never from your
home directory. With the NVIDIA Container Toolkit, give the container the
GPUs with `--device nvidia.com/gpu=all`. To list the published tags (Podman
shows at most 25 unless `--limit` says otherwise):

```sh
podman search --list-tags --limit 100 ghcr.io/sergioffpc/umbra
```

On a Mac with Apple M2 or later, Podman runs the arm64 image natively in its
Linux virtual machine, without Rosetta. Give the machine most of the Mac's
cores and memory, then run umbra from the directory of your scenes:

```sh
podman machine init --cpus <cores> --memory <MiB>
podman machine start
podman run --rm ghcr.io/sergioffpc/umbra:X.Y.Z devices
podman run --rm --userns=keep-id:uid=65532,gid=65532 -v "$PWD:/work" \
  ghcr.io/sergioffpc/umbra:X.Y.Z render scene.usda
```

`devices` lists the CPU device of the machine, and no GPU. The image Podman
pulled is the arm64 one:

```sh
podman image inspect --format '{{.Architecture}}' \
  ghcr.io/sergioffpc/umbra:X.Y.Z    # arm64
```

The image holds the license texts of Umbra and of every component in it in
`/opt/umbra/share/licenses/`, and the copyright file of each Ubuntu package
in `/usr/share/doc/<package>/`. FFmpeg's libraries, `libavcodec`,
`libavformat` and `libavutil` in `/opt/umbra/lib/`, are under the LGPL
2.1 or later: you may replace them with your own build, and their source,
with the script that configured it, is in
`/opt/umbra/share/source/FFmpeg.tar.gz`.

### Verify the image

The release workflow signs the image with cosign, keyless, under its own
identity, and attests its SLSA build provenance: the manifest list that the
tags name, and each platform image in it, which also carries the attestation
of its SPDX SBOM. To check the signature of the manifest list, with
[cosign](https://docs.sigstore.dev/cosign/):

```sh
cosign verify ghcr.io/sergioffpc/umbra:X.Y.Z \
  --certificate-identity-regexp \
  '^https://github\.com/sergioffpc/umbra/\.github/workflows/release\.yml@refs/tags/v' \
  --certificate-oidc-issuer https://token.actions.githubusercontent.com
```

and its build provenance, with the [GitHub CLI](https://cli.github.com/):

```sh
gh attestation verify oci://ghcr.io/sergioffpc/umbra:X.Y.Z \
  --repo sergioffpc/umbra
```

A platform image is verified by its digest, which the manifest list names
for each platform:

```sh
docker buildx imagetools inspect ghcr.io/sergioffpc/umbra:X.Y.Z
```

prints, under `Manifests:`, each platform's `Name:`,
`ghcr.io/sergioffpc/umbra:X.Y.Z@sha256:<digest>`, and its `Platform:`,
`linux/amd64` or `linux/arm64` (Podman: `podman manifest inspect
ghcr.io/sergioffpc/umbra:X.Y.Z`, the `digest` of each entry of
`manifests`). With that digest, check the platform image's signature, its
build provenance and its SBOM:

```sh
cosign verify ghcr.io/sergioffpc/umbra@sha256:<digest> \
  --certificate-identity-regexp \
  '^https://github\.com/sergioffpc/umbra/\.github/workflows/release\.yml@refs/tags/v' \
  --certificate-oidc-issuer https://token.actions.githubusercontent.com
gh attestation verify oci://ghcr.io/sergioffpc/umbra@sha256:<digest> \
  --repo sergioffpc/umbra
gh attestation verify oci://ghcr.io/sergioffpc/umbra@sha256:<digest> \
  --repo sergioffpc/umbra --predicate-type https://spdx.dev/Document/v2.3
```

The SBOM of a platform image lists its Ubuntu packages with their versions
and architecture, Umbra, and the third-party components built into it with
their versions and licenses.

The [GitHub Release](https://github.com/sergioffpc/umbra/releases) of each
version carries its release notes and, as Sigstore bundles, the build
provenance (`umbra-X.Y.Z.intoto.jsonl`) and the signature
(`umbra-X.Y.Z.sigstore.json`) of the manifest list. For each platform image,
`amd64` and `arm64`, it carries its build provenance
(`umbra-X.Y.Z-<arch>.intoto.jsonl`), its signature
(`umbra-X.Y.Z-<arch>.sigstore.json`) and its SBOM
(`umbra-X.Y.Z-<arch>.spdx.json`).

## Usage

`umbra help` lists the commands, and `umbra help <command>` every option of
one. The sections below show the options each task needs.

### The environment umbra needs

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

### Completing commands in bash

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

### Rendering a scene

```sh
umbra render scene.usda
```

A render writes its render products into its run directory, named as the
stage's render settings say (see [Preparing a scene](#preparing-a-scene)),
and shows on stderr the devices it renders on and the progress of each phase.
The repository's reference scene, the Cornell box, renders a 512×512 image
with its color, albedo, normal, depth and denoised color into
`renders/cornell_box/final/cornell_box.exr`:

```sh
umbra render examples/cornell_box.usda
```

`--settings=<prim>` renders with another RenderSettings prim than the one
the stage names.

### Where a render writes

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
report, and none refuses or deletes another's. In it, each render product
is written where its `productName` says, relative to the run directory,
the render writes one `stats.<frame>.json` per frame (see
[Reporting a render's figures](#reporting-a-renders-figures)), and the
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

### Choosing the devices

```sh
umbra devices                                  # the devices umbra can render on
umbra render scene.usda --devices=cpu0,gpu0    # render on these only
```

A device is a CPU NUMA node (`cpu0`, `cpu1`, …) or an NVIDIA GPU (`gpu0`,
`gpu1`, …). `umbra devices` lists every CPU node and every GPU, and says
which GPUs umbra can use. By default a render uses every CPU node and every
usable GPU, and they share each frame's work.

`umbra render` renders as two processes: a coordinator, which reads the
render settings, hands out each frame's samples, gathers what was rendered,
denoises and writes the images, and a render node, which it starts itself
and which opens the scene and renders on the devices `--devices` names. The
two talk over TCP on the machine's loopback, as the render nodes of a
cluster talk over the network (see [Clusters](#clusters)), and share no
memory.

### Rendering a range of frames

```sh
umbra render scene.usda --frames=1..24             # time codes 1 to 24, both included
umbra render scene.usda --frames=12                # one frame
umbra render scene.usda --frames=1..24 --step=2    # every other time code
```

By default, a render covers the stage's start to end time codes. Put `$F4`
in a product's name to write each frame to its own file. A render of several
frames needs one in every product's name, or each frame would write over the
last: without one, umbra refuses with a usage error before anything renders.
A render of one frame may name its product without one.

Each file of a frame holds two OpenEXR attributes that place it in its
sequence: `frame`, its time code, and `framesPerSecond`, the stage's
`timeCodesPerSecond` (24 when the stage authors neither it nor
`framesPerSecond`) as an exact fraction. An integer rate is `24/1`. A rate
within 0.002 of an NTSC rate, written as a rounded decimal, is that rate's
exact fraction (23.976 is `24000/1001`, 29.97 is `30000/1001`, and so are
59.94, 47.952 and 119.88). Any other rate is the closest fraction with a
denominator of at most 1000, exact for up to three decimals (12.5 is
`25/2`). A render whose rate has no such fraction (0, negative, below 1/2000 or above a million) warns, and
its files carry `frame` alone.

```sh
oiiotool --info -v renders/scene/final/1-24/frame.0001.exr    # shows frame and framesPerSecond
```

### Checking a render without rendering it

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
{"scene":"shot010","settings":"final","directory":"/mnt/renders/shot010/final","frames":[1.0,3.0,5.0]}
```

`directory` is `<root>/<scene>/<settings>`, absolute, the parent of the run
directories (see [Where a render writes](#where-a-render-writes)); `frames`
are the time codes the render would render, after `--step`, the stage's
range without `--frames`, and `[null]` for a stage that renders its default
time alone. A render farm checks a job this way before it queues it.

### Making a movie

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
frame token and extension: `beauty.$F4.exr` makes `beauty.mp4`. A product without
a frame token holds one image, which makes no movie: it is left out with a
warning. Settings without products render `<scene>.<frame>.exr`, whose movie
is `<scene>.mp4`.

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

### Watching a render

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
black until the frame is written. The OpenEXR files are
written as usual.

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

### Suspending and cancelling a render

A render is running from its first frame until it completes, is suspended,
is cancelled or fails. Each key has one meaning while it runs:

| Signal | The render is | What happens | Exit status |
| --- | --- | --- | --- |
| SIGTERM, SIGTSTP (Ctrl-Z) | suspended | The coordinator hands out no more samples and asks every render node to stop: each finishes the batch of samples its devices render and sends what it rendered, and the frame in progress is written to the checkpoint. Then a line says the render is suspended, and that running the same command again resumes it: umbra has exited, so there is no `fg`. | 75 |
| A first SIGINT (Ctrl-C) | still running | Nothing is cancelled. For 5 seconds, the progress line ends with a countdown, `\| Ctrl-C again within 3 s to cancel`; when stderr is not a terminal, one log line says the same. After them, the progress line is as before, and a later Ctrl-C asks again. | |
| A second SIGINT (Ctrl-C) within 5 seconds | cancelled | Nothing of the frame in progress is written, and the checkpoint is deleted. | 130 |
| SIGINT, SIGTERM or SIGTSTP while it suspends or cancels | unchanged | Nothing: each says `already suspending; Ctrl-\ ends at once`, or `already cancelling; Ctrl-\ ends at once`. A Ctrl-C does not turn a suspend into a cancel. | |
| SIGQUIT (Ctrl-\\) | ended at once | umbra writes its threads' stacks and dies (see [Where umbra is working](#where-umbra-is-working)), without waiting for the render nodes; the last checkpoint written every 15 minutes stays. | 131 |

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
var of each product of each frame in progress, named `<product>/<var>` with
the product's index in the render settings (`0/color`) for the oldest frame,
and `next/<product>/<var>` for the frame after it, as float32 means of the
samples rendered so far. Each part's header says which: `umbra:frame`,
`umbra:frameInProgress`, 1 on the parts of the frame after the oldest,
`umbra:product`, `umbra:file`, `umbra:var`, `umbra:samplesPerPixel`, the
samples per pixel of the product, `umbra:passes`, those rendered, and
`umbra:passRanges`, which ones, as half-open ranges (`[0,36) [40,52)`). It
also names the run, so that the checkpoint is known to belong to it:
`umbra:version`, `umbra:commit`, `umbra:scene`, `umbra:settings`,
`umbra:layers`, the SHA-1 of every layer of the stage, and `umbra:files`,
the size and modification time of every texture the render reads.

```sh
oiiotool --info -v renders/scene/final/checkpoint    # its parts and their headers
```

A checkpoint is written next to the last one and renamed over it once it is
on the disk, so a crash while it writes leaves the last one whole. The
coordinator writes it from the images it gathered, which lag the render by
at most a second on one machine; no render node waits for it. A
checkpoint that takes more than 5% of the interval is warned
about: the run directory's disk is slow for the size of the frame. The run
directory holds the checkpoint after a suspend or a failure, so the same
command, run again, resumes the render.

On a cluster, the checkpoint holds what every render node has sent the
coordinator, at most a minute behind the render (see
[Clusters](#clusters)).
When the render suspends, every render node finishes the samples it holds,
sends the coordinator what it rendered, which goes into its checkpoint, and
looks for the next coordinator, as at the end of any render.

### Resuming a render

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

The resumed render skips the frames written before the checkpoint, starts
the frames in progress from the samples the checkpoint holds, renders only
those it does not hold, and goes on to the frames after them. Its images are
those of a render that never stopped, up to the rounding of the mean of
their samples. It writes the stats files of the frames it renders, and
replaces the file of the frame it resumes. The render nodes, their devices,
their number and the cluster may differ from the first render's. Each task
of a render farm resumes on its own, in its own run directory.

The checkpoint's samples are of the scene as it was, so umbra resumes only
the same render: it refuses, with a usage error that names what changed,
when umbra's version or commit, the scene's file, the render settings
prim, a layer of the stage (its SHA-1), a texture (its size or
modification time) or the frames (`--frames`, `--step`) are not the
checkpoint's. The scene's file may be named by another path of the same
file name: from another directory, by its absolute path or through a
symlinked directory; a file of the same name elsewhere is another scene.
Nothing overrides that, and umbra keeps the checkpoint: the error says to
remove the run directory to render again.

### Running umbra on a farm

A job scheduler runs `umbra render` as it runs any batch job, and talks to
it through its signals and its exit status. umbra has no time limit of its
own: the scheduler decides how long a job may run, and ends it with
SIGTERM.

- **SIGTERM suspends.** umbra hands out no more samples, has its render
  nodes send what they rendered, writes the frame in progress to the
  checkpoint and the frames done to their files, and exits with 75.
  Running the same command again resumes it, on this machine or another
  that sees the same `--root`.
- **Give it a grace period.** Between SIGTERM and SIGKILL, leave the
  render time to finish the batch of samples its devices are on, fold its
  render nodes' films and write the checkpoint; the line that starts with
  `Suspended:` says it is done. A render killed before then resumes from
  its last periodic checkpoint, at most 15 minutes old.
- **The exit status says what to do next**:

  | Status | The job |
  | --- | --- |
  | 0 | completed |
  | 75 | suspended: requeue it, with the same command |
  | 1 | failed: it may be retried |
  | 2 | a usage error: a retry fails the same way |
  | 130 | cancelled |

- **Each frame's figures** are in `stats.<frame>.json` in the run
  directory (see [Reporting a render's figures](#reporting-a-renders-figures)).

penumbra, umbra's own render farm manager, runs umbra this way (see
[penumbra, umbra's render farm](#penumbra-umbras-render-farm)). Without a
scheduler, `timeout` gives a render a budget the same way;
`--preserve-status` keeps umbra's exit status rather than its own 124:

```sh
timeout --preserve-status -s TERM -k 10m 8h umbra render scene.usda   # exit 75
umbra render scene.usda                                               # the rest
```

### Clusters

A cluster is one coordinator, the `umbra render` that reads the scene's
render settings and writes its images, and the render nodes that find it on
the network and render it: `umbra join` on other machines, beside
the render node `umbra render` starts on its own. Both name the cluster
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
Joined render-01 (192.168.1.7:41234) as render node 2
The run of render-01 (192.168.1.7:41234) ended
The coordinator of cluster 'studio' on render-01 (192.168.1.7:41234) withdrew its announcement
```

A render node renders on every device of its machine, or on those
`--devices` names, as `umbra render` does:

```sh
umbra join --cluster=studio --devices=gpu0,gpu1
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
(see [Hints at the end of a run](#hints-at-the-end-of-a-run)).
The coordinator gathers each image from them, then denoises and writes it;
the images are those one machine renders, up to the rounding of the last
bits of a float. A render node
started by hand on the coordinator's machine connects to it over the
loopback, as the one `umbra render` starts does.

With `--devices=none` the coordinator starts no render node of its own,
and renders with the render nodes that join it alone; without `--cluster`
none can, so that is an error:

```sh
umbra render scene.usda --cluster=studio --devices=none
```

The coordinator gives up on a render node that sends it nothing for 5 s,
whose connection closes, or that holds samples and sends nothing it
rendered for long, and the render goes on without it: the samples it held
go to the others, so the image still gets every sample, and none twice. A
render node whose coordinator is gone gives up on the run, frees its
devices and searches again:

```text
warning: Lost render node 2 (render-02): its connection closed
```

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

A render node also ignores a coordinator of another version of umbra's
protocol, with a warning, once per coordinator.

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

Multicast does not cross Docker's bridge network, so umbra in a container
takes part in a cluster only on the host's network, with `--network host`:

```sh
docker run --rm --network host -v "$PWD:/work" ghcr.io/sergioffpc/umbra:X.Y.Z \
  join --cluster=studio
```

Any program that browses DNS-SD sees the coordinators on the network, such
as `avahi-browse -r _umbra._tcp`; umbra needs no daemon of its own, and
shares the mDNS port with `avahi-daemon` when one runs. The announcement
is not authenticated: any machine can see it, or announce the cluster's
name first.

At the end of a distributed render, after the last frame's summary, the
coordinator prints the cluster map: which render nodes, and which devices
inside each, rendered most of the render's passes, and which are fastest.

```text
Cluster map: 4,096 passes on 2 render nodes
  render node 1 (render-01), 2 devices: 3,072 passes (75%), 102.4 passes/s; per frame sync 2.31 s, commit 312 ms; peak RSS 9.8 GiB, 3.2 GiB at most on a device; waiting 1.20 s (2%)
    cpu0 (cpu): 1,024 passes (25% of the render, 33% of render node 1), 34.1 passes/s; waiting 1.20 s (4%)
    gpu0 (gpu): 2,048 passes (50% of the render, 67% of render node 1), 68.3 passes/s; waiting 0 ms (0%)
  render node 2 (render-02), 1 device: 1,024 passes (25%), 34.1 passes/s; per frame sync 2.12 s, commit 305 ms; peak RSS 9.6 GiB, 3.1 GiB at most on a device; waiting 2.40 s (8%); a device sat out frame 1003; lost
    gpu0 (gpu): 1,024 passes (25% of the render, 100% of render node 2), 34.1 passes/s; waiting 2.40 s (8%)
```

Each render node's row gives its passes and their percentage of the
render's, its rate, in passes per second of the time it took part in the
render, its mean sync and commit per frame, its peak memory and the most
memory one of its devices held, its devices' time waiting for work, the
frames in which one of its devices sat out, its render data too large for
it, and whether it was lost. Under it, each device's row gives its passes,
their percentage of the render's and of its render node's, its rate, and
its time waiting for work, in seconds and as a percentage of its time in
the render. The render nodes' percentages add up to 100%, and each render
node's devices' to its own. A render node lost keeps the passes of the
films it sent before; they are split between its devices as the figures it
sent of the frames before say. Much waiting means the passes came too few,
or too slowly, to keep the device busy.

### Messages and logging

umbra writes its messages to stderr, one line each, and nothing else to
stdout but results, such as the listing of `umbra devices`. Errors, warnings
and the progress of the render are always shown; `-q` (`--quiet`) shows
errors only.

Each phase of a render ends with its time and how much work it was, and
each frame with a summary of its phases and the peak memory umbra held:

```text
Loading stage: 100% (1/1 layers), 3 ms, 27 prims, done.
Syncing scene: 100% (13/13 prims), 15 ms, 30 triangles, 4.6 KiB, done.
Committing scene: 100% (2/2 devices), 4 ms, 62.7 KiB, done.
Rendering renders/cornell_box/final/cornell_box.exr: 100% (256/256 spp), 1.70 s, 262,144 pixels, done.
Denoising renders/cornell_box/final/cornell_box.exr: 100% (262,144/262,144 pixels), 104 ms, done.
Writing renders/cornell_box/final/cornell_box.exr: 100% (1/1 files), 267 ms, 411.1 KiB, done.
Frame default: 2.62 s (sync 15 ms, commit 4 ms, render 1.70 s, denoise 104 ms, write 267 ms), peak RSS 668.7 MiB
```

A frame is named by its time code; the one frame of a stage without time
codes, rendered at USD's default time, is named `Frame default`.

A render of more than one frame ends with one more line: its whole time,
from loading the stage to writing the last file, the time of loading the
stage, and each other phase's mean per frame. A render that waited on
something outside umbra, the disk, the network, or the limits of a
container, then ends with hints that say which setting of the system would
lift it (see [Hints at the end of a run](#hints-at-the-end-of-a-run)).

`UMBRA_LOG` adds the details of umbra's work, for diagnosing a problem. It
is a comma-separated list of entries, each a level for every component or
`<component>=<level>` for one, and optionally `:<destination>`:

```sh
UMBRA_LOG=debug umbra render scene.usda                # debug messages of everything
UMBRA_LOG=debug,gpu=trace umbra render scene.usda      # and trace messages of the GPU
UMBRA_LOG=usd=debug:/tmp/usd.log umbra render scene.usda   # appended to a file
UMBRA_LOG=debug:3 umbra render scene.usda 3>debug.log  # to file descriptor 3
```

- **Levels**: `debug`, and `trace`, which only debug builds have; the
  release image is a release build.
- **Components**: `core`, `device`, `gpu`, `usd`, `osl`, `oiio`, `ocio`,
  `oidn`, `vdb`, `osd`, `embree`, `cluster` and `ffmpeg`.
- **Destinations**: a file descriptor from 2 to 9, or the absolute path of a
  file the messages are appended to. A destination that cannot be opened
  stops umbra before any work starts.

At `debug`, the `usd` component breaks loading the stage and the sync
down: the bytes of the stage's layers on disk; the time loading spent
blocked on IO, and the major page faults and bytes umbra read and wrote
meanwhile (see `blocked_seconds` below); the prims that synced by
type, the meshes with how many were diced; each type's work, summed across
the threads that sync prims in parallel, so it can exceed the sync's own
time; the dicing's work beside its wall time and the CPU time umbra used
meanwhile, which shows how many cores refined the meshes, and its
triangles before and after; and the bytes the host copies hold, by kind.
At `trace`, each diced mesh has a line of its own.

```text
debug: usd: layers: 1 layer, 6.3 KiB on disk (0 with no file)
debug: usd: load: blocked on IO 0 ms; 0 major faults, 0 B read, 0 B written
debug: usd: sync: 7 meshes (7 diced), 3 materials, 1 light, 1 camera, 1 render settings
debug: usd: sync work: meshes 1.36 s, materials 1 ms, lights 1 ms, cameras 0 ms, render settings 0 ms
debug: usd: dicing: 7 meshes, 1.36 s of work in 264 ms, 1.38 s of CPU, 30 → 4,653,167 triangles
debug: usd: host copies: 186.6 MiB: points 35.6 MiB, indices 124.3 MiB, primvars 26.7 MiB, instances 1.0 KiB, materials 1.4 KiB, lights 512 B, cameras 136 B
```

The `device` component breaks the commit and each product down per device
at `debug`. The commit has one line per device: the bytes it holds after the commit, the
bytes it copied into its memory, its acceleration structures kept, refitted
and rebuilt, and its top level, each with its time. Each product's render
gives each device's sample passes, its share of them and its time, then the
merge of the devices' films, and the write the file's vars, channels and
compression, and the same IO figures as the load's. These are a render
node's lines, which the render node `umbra render` starts writes beside the
coordinator's:

```text
debug: device: commit cpu0: 38.4 KiB held, 4.5 KiB copied in 0 ms; 0 structures kept, 0 refit, 8 rebuilt in 0 ms; top level 8 instances in 0 ms
debug: device: commit gpu0: 24.3 KiB held, 2.5 KiB copied in 1 ms; 0 structures kept, 0 refit, 8 rebuilt in 1 ms; top level 8 instances in 1 ms
debug: device: render renders/cornell_box/final/cornell_box.exr cpu0: 144 passes (56%) in 2.75 s
debug: device: render renders/cornell_box/final/cornell_box.exr gpu0: 112 passes (44%) in 2.67 s
debug: device: merge renders/cornell_box/final/cornell_box.exr: 2 films, 22.0 MiB, 38 ms
debug: oiio: write renders/cornell_box/final/cornell_box.exr: 5 vars, 15 channels, zip compression; blocked on IO 1 ms; 0 major faults, 0 B read, 412.0 KiB written
```

At `debug`, the `device` component also checks each change set before any
device commits it, against the change sets before it: an inconsistency
stops the render with an internal error that names it. Each commit then
logs what the devices hold, with a digest of it that does not depend on the
ids umbra gave the prims, so two renders of one stage can be compared:

```text
debug: device: change set check: change set 1: 7 prototypes (7 instances, 30 triangles, 0 emissive), 1 light, 3 materials, 1 camera, 0 textures added, 0 updated, 0 removed
debug: device: change set check: change set 1 is consistent; it holds 7 prototypes, 1 light, 3 materials, 1 camera, 0 textures (state d33c103d7089f303)
```

The coordinator's `cluster` component says at `debug` how each render node
joins, with its host, address and devices, and whether it was accepted or
why it was refused; each block of passes it assigns, with the rate that
sized it and the passes left to hand out; each render node's commit, what
fit and what sat out; and each leave, with the passes returned.

At `trace`, each device's line is followed by each batch of passes it
rendered: its first pass, its passes and its time, and each commit's line
by what it built, refitted or rebuilt of each prim.

When reporting a problem, run with `UMBRA_LOG=debug` and attach what it
prints.

### Reporting a render's figures

Every render writes the figures of each frame to a file of its own in the
run directory, `stats.<frame>.json` beside the frame's images, for a script
to read: one JSON object, on one line. The frame is numbered as the files
of a product named `$F4` are, its fraction kept: `stats.0001.json`,
`stats.0012.5.json`; a render of the default time writes `stats.json`.

```sh
umbra render scene.usda --settings=/Render/final --frames=1..24
jq '.render_seconds' renders/scene/final/1-24/stats.*.json   # each frame's render time
jq -s 'map(.render_seconds) | add' renders/scene/final/*/stats.*.json   # over every run
```

The coordinator writes the report: a frame's file comes once its products
are written and every render node that rendered it, the one `umbra render`
forks included, has sent its figures of it, while the next frame renders.
It is written whole to `stats.<frame>.json.tmp`, then renamed, so a script
never reads half a frame under its name, the files of the frames done
survive a render that is interrupted, and they can be read while the render
goes on. A render killed while it writes one leaves at most that `.tmp`
file. A file that
cannot be written is said on stderr, and the render goes on. The option
changes nothing else on stderr, and writes nothing to stdout. A render of
several frames has no file of totals: its frames' files add up to it.

Each file stands alone: it says which run it measured. Each render node
sends the coordinator its own figures of each frame once the frame is
over, and the file carries them, raw, under `render_nodes`, its load of the
stage with the first frame it rendered. One file, wrapped here for
reading:

```json
{"schema": 3,
 "run": {"umbra": "0.1.0", "commit": "0fcdbdb02ceb", "scene": "shot.usda",
         "settings": "/Render/final"},
 "frame": 1001, "seconds": 31.2, "end_seconds": 40.6, "render_seconds": 30.1,
 "peak_rss_bytes": 1073741824,
 "products": [{"file": "renders/shot/final/1001-1100/beauty.1001.exr", "pixels": 2073600,
               "render": {"samples_per_pixel": 512, "films": 61},
               "denoise": {"seconds": 0.845, "device": "cpu"},
               "write": {"seconds": 0.096, "bytes": 33182510, "vars": 5, "channels": 15,
                         "compression": "zip", "blocked_seconds": 0.001,
                         "major_faults": 0, "read_bytes": 0,
                         "written_bytes": 33185792}}],
 "render_nodes": [
   {"number": 1, "host": "render-01", "passes": 384, "films": 31,
    "received_bytes": 1029701632, "rate": 12.8, "passes_returned": 0,
    "film_interval_seconds": 12.0, "film_seconds": 0.31,
    "load": {"seconds": 0.412, "layers": 3, "prims": 1204, "layer_bytes": 1288490,
             "fileless_layers": 1, "blocked_seconds": 0.002, "major_faults": 12,
             "read_bytes": 0, "written_bytes": 0},
    "seconds": 33.4, "peak_rss_bytes": 10522669875,
    "sync": {"seconds": 2.31, "prims": 1204, "triangles": 18400000, ...},
    "commit_seconds": 3.12,
    "devices": [{"name": "gpu0", "kind": "gpu", "fit": "fits",
                 "commit": {"name": "gpu0", "seconds": 3.1, "held_bytes": 1288490188, ...},
                 "passes": 384,
                 "products": [{"passes": 384, "seconds": 29.9, "waiting_seconds": 0.4}],
                 "waiting_seconds": 0.7}],
    "film_wait_seconds": 0.02,
    "system": {"major_faults": 12, "memory_stalled_seconds": 0,
               "memory_limit_bytes": null, "memory_limit_reached": 0,
               "cpu_limit": null, "throttled_seconds": 0, "cpus": 32},
    "scene_file_system": null},
   {"number": 2, "host": "render-02", "passes": 128, "films": 9,
    "received_bytes": 303038464, "rate": 4.3, "passes_returned": 6,
    "film_interval_seconds": 12.0, "film_seconds": 0.29,
    "lost": true, "reason": "its connection closed"}]}
```

Sizes and counts are integers, and times are seconds as numbers. A field's
name gives its unit: `…_bytes` in bytes, `seconds` in seconds.

| Field | Meaning |
| --- | --- |
| `schema` | The version of these fields: 3. Version 2 had the same fields, as one line per frame of a run's `stats.jsonl`; version 1, before every render went through a coordinator, had the local render's figures at the top of the line. |
| `run.umbra` | umbra's version. |
| `run.commit` | The commit umbra was built from, ending in `-dirty` when its tree had changes; null when unknown. |
| `run.scene` | The scene, as given on the command line. |
| `run.settings` | The path of the RenderSettings prim rendered with. |
| `frame` | The frame's time code; null for the default time of a stage without one. |
| `seconds` | The frame's whole time on the coordinator, from its announcement to the end of its last write. |
| `end_seconds` | When the frame ended, the end of its last write, in seconds from the start of the run. The difference of two frames' is the wall time between their ends. |
| `render_seconds` | The frame's render, from its announcement to its last film folded. |
| `peak_rss_bytes` | The peak memory the coordinator held since it started, at the frame's end. |
| `products` | The frame's render products, in the render settings' order. |
| `products[].file` | The product's file. |
| `products[].pixels` | The pixels of the product's data window: those it renders, and those its denoise, when it has one, denoises, every one. |
| `products[].render.samples_per_pixel` | The samples rendered for each pixel. |
| `products[].render.films` | The partial films folded into the product's image. |
| `products[].denoise.seconds` | The time of denoising the product; `denoise` is absent for a product that does not denoise. |
| `products[].denoise.device` | Where the product was denoised: `cpu`, on the coordinator. |
| `products[].write.seconds` | The time of writing the product's file: each product writes one. |
| `products[].write.bytes` | The size of the file written, on disk. |
| `products[].write.vars` | The product's render vars, each a layer of the file. |
| `products[].write.channels` | The channels of every layer of the file. |
| `products[].write.compression` | How the file's pixels are compressed: `zip`. |
| `products[].write.blocked_seconds` | The time of the write during which umbra's cgroup was blocked on IO, from its pressure stall information; null when it cannot be read. See below. |
| `products[].write.major_faults` | The page faults of the write that read their page from the disk. |
| `products[].write.read_bytes` | The bytes the write read from the disk. |
| `products[].write.written_bytes` | The bytes the write wrote, counted as they reach the page cache, before the kernel writes them to the disk: about the file's size. |
| `render_nodes` | Each render node that took part in the frame, in the order they joined. |
| `render_nodes[].number`, `host` | The render node, by its number in the run and its host's name. |
| `render_nodes[].passes`, `films` | The passes the coordinator folded from its films of the frame, and those films. |
| `render_nodes[].received_bytes` | The bytes the coordinator received from it over the frame: its films, mostly. |
| `render_nodes[].rate` | Its passes per second, as its films measured it; null before one did. |
| `render_nodes[].passes_returned` | The passes it held that returned as it went, to be rendered again. |
| `render_nodes[].film_interval_seconds` | Its film interval over the frame, how often it sent the coordinator what it rendered, as the coordinator chose it: the mean over the blocks of samples it was handed; null when it was handed none. |
| `render_nodes[].film_seconds` | What each image it sent cost the coordinator over the frame, from letting it go to folding it whole, receiving it included: the mean over its images; null when none was folded. |
| `render_nodes[].lost`, `reason` | Present only for a render node lost during the frame, its connection closed or silent: `true`, and why. Such an entry holds only the fields above, the coordinator's measures, since the render node sent no figures of the frame. |
| `render_nodes[].left` | Why it left during the frame, cleanly; absent when it stayed. |
| `render_nodes[].load.seconds` | The time of its loading the stage; `load` comes with the first frame the render node rendered only. |
| `render_nodes[].load.layers` | The layers composed into the stage. |
| `render_nodes[].load.prims` | The prims a render traverses: active, loaded, defined and not abstract. |
| `render_nodes[].load.layer_bytes` | The on-disk sizes of the stage's layers backed by a file, summed. |
| `render_nodes[].load.fileless_layers` | The layers backed by no file (anonymous, in memory), which count 0 in `layer_bytes`. |
| `render_nodes[].load.blocked_seconds` | The time of the load during which its cgroup was blocked on IO, as `products[].write.blocked_seconds`. |
| `render_nodes[].load.major_faults` | The page faults of the load that read their page from the disk: OpenUSD memory-maps `.usdc` layers, so these are its reads of them. |
| `render_nodes[].load.read_bytes` | The bytes the load read from the disk; those the page cache served count 0. |
| `render_nodes[].load.written_bytes` | The bytes the load wrote to the disk. |
| `render_nodes[].seconds` | Its frame, from the start of its sync, which ran while the frame before rendered, to the frame's end. |
| `render_nodes[].peak_rss_bytes` | Its own peak memory since it started. |
| `render_nodes[].sync.seconds` | The time of syncing the stage's prims into umbra. |
| `render_nodes[].sync.prims` | The prims synced: every prim on the first frame, those that changed on a later one. |
| `render_nodes[].sync.triangles` | The triangles of the meshes synced, a subdivided mesh's after dicing. |
| `render_nodes[].sync.host_copy_bytes` | The bytes its copies of the synced prims hold, before they go to the devices: the sum of `sync.host_copies`. |
| `render_nodes[].sync.host_copies` | Those bytes by kind: `points_bytes`, the meshes' points; `indices_bytes`, their triangles and other indices; `primvars_bytes`, the values of their primvars and normals, and of their instances' primvars; `instances_bytes`, the transforms of the meshes' and lights' instances; `materials_bytes`, `lights_bytes` and `cameras_bytes`. |
| `render_nodes[].sync.prim_types` | The syncs of each type of prim, `meshes`, `materials`, `lights`, `cameras`, `instancers`, `settings` (the RenderSettings prims) and `unsupported` (the rprims of the types umbra does not take): the `prims` synced, and their `work_seconds`, their times summed across the threads that sync in parallel, which can exceed `sync.seconds`. |
| `render_nodes[].sync.dicing` | The subdivided meshes diced: their count, `meshes`; their `work_seconds`, summed as above; `seconds`, from the first dicing's start to the last one's end; `cpu_seconds`, the CPU time umbra used over those seconds, on every thread, which shows how many cores diced; and their `cage_triangles` before dicing and `triangles` after. |
| `render_nodes[].commit_seconds` | Its commit of the frame: the change set's build, then its slowest device's. |
| `render_nodes[].devices` | Each of its devices: its `name`, `kind` (`cpu` or `gpu`), whether the frame's data `fit` it or it `sat_out` the frame, its `commit`, below, the `passes` it rendered, its render of each product, in their order (`passes`, `seconds` and, of those, `waiting_seconds`), and its `waiting_seconds` over the frame: the time it had no pass to render while the frame was current, waiting for a block of passes or for a product to end, and, once it left the frame's last product, until the frame ended. The sync, the commit and a frame it sat out are no waits. |
| `render_nodes[].devices[].commit` | The device's commit: its `name` and the `seconds` its commit took, then the parts of that time below. |
| `render_nodes[].devices[].commit.held_bytes` | The bytes the device's own allocations hold after the commit: its copies of the scene, its acceleration structures and its image, those Embree or CUDA allocate for it included. |
| `render_nodes[].devices[].commit.copied_bytes` | The bytes the commit copied or uploaded into the device's memory: almost none for a scene that did not change. |
| `render_nodes[].devices[].commit.copy_seconds` | The time of the rest of the commit: the copies or uploads, and the waits for them. |
| `render_nodes[].devices[].commit.structures_kept` | The acceleration structures of meshes and lights the device kept as they were. |
| `render_nodes[].devices[].commit.structures_refit` | Those it refitted to points that moved. |
| `render_nodes[].devices[].commit.structures_rebuilt` | Those it built anew, for the first time or again. |
| `render_nodes[].devices[].commit.structures_seconds` | The time of the refits and builds. |
| `render_nodes[].devices[].commit.top_level_instances` | The instances of the top-level structure, which the device rebuilds at every commit. |
| `render_nodes[].devices[].commit.top_level_seconds` | The time of that rebuild. |
| `render_nodes[].film_wait_seconds` | The time its devices waited for passes while a film of theirs was still being sent, summed over its devices: what `network-buffer` reads. |
| `render_nodes[].system` | Its machine over the frame: `major_faults`, `memory_stalled_seconds`, `memory_limit_bytes`, `memory_limit_reached`, `cpu_limit`, `throttled_seconds` and `cpus`, as the hints read them; null where it cannot be read. |
| `render_nodes[].scene_file_system` | The network file system the scene's file is on, as the render node sees it (`nfs`, `smb`); null on a local one. |
| `hints` | The hints the frame fired (see [Hints at the end of a run](#hints-at-the-end-of-a-run)), each with its `rule`, the `render_node` it is about when it is about one, by its host's name, the `figures` it read, by name, its `finding` and its `remedy`, as the log writes them. Absent when the frame fired none. |

The time blocked on IO tells a load or a write that waited on the disk from
one that parsed or compressed: a large share of `seconds` in
`blocked_seconds`, with `read_bytes` or `major_faults` high, means a slow,
cold or throttled disk; near zero, from a warm page cache, means the time
went to umbra's own work. It is the wall time during which at least one
task of umbra's cgroup (v2) was stalled on IO, read from the `io.pressure`
file of that cgroup. In a container, the cgroup is the container's, and the
time is umbra's. Outside one, the cgroup is the user's session, so the IO
of every other process of the session in the same span counts too. Without
cgroup v2, or with the kernel's pressure stall information disabled, it is
`null`, and the other three figures are still given; they are umbra's own
wherever it runs.

Adding a field keeps `schema` at its version; renaming or removing one, or
changing what it holds, bumps it. A script that ignores the fields it does
not know reads every line of the same `schema`.

### Hints at the end of a run

A render that waited on something outside umbra ends with hints: each says
what held the render back, the figures that show it, and which setting of
the system would lift it. On a distributed render the coordinator reads them
all: those of a machine once for itself and once for each render node, from
the figures it sent, each then naming it, those of the network and `film-interval` once for
each render node's connection, and `too-few-passes` once per frame. They come after the render's summary, and on a distributed render after the cluster map, at info,
each once however many frames fired it, and each line starts with `hint:`,
its remedy indented under it:

```text
hint: the container's CPU limit, 4 CPUs, held umbra back 12.00 s of the frame's 40.00 s (30%); its threads may run on 32 CPUs.
      Give the container the CPUs umbra runs on:
      podman run --cpus=32 ...
      docker run --cpus=32 ...
```

A hint fires only when a figure of the render and a figure of the system
agree on the cause; a phase shorter than a second fires none. On a healthy
machine a render ends with no hint. The rules, by the name the report gives
them:

| Rule | Fires when | Remedy |
| --- | --- | --- |
| `memory-limit` | The frame took 1,000 major page faults or more while umbra's cgroup reached its memory limit. | A memory limit for the container of 1.5 times the larger of the peak RSS and the limit, in GiB: `podman run --memory=24g` or `docker run --memory=24g`. |
| `cpu-limit` | The cgroup's CPU limit, below the CPUs umbra may run on, throttled umbra 10% of the frame or more. | A CPU limit of the CPUs umbra may run on: `podman run --cpus=32` or `docker run --cpus=32`. |
| `load-io` | Loading the stage was blocked on IO half its time or more. | On a network mount, the commands that measure its throughput (`dd`) and the link's speed (`ethtool`); on a disk, `iostat -x 1`, whose `r_await` is the disk's latency. |
| `write-io` | Writing a product was blocked on IO half its time or more. | As `load-io`, for the file written; on a disk, `w_await`. |
| `network-buffer` | A render node's devices waited for passes, while a film of theirs was still being sent, 10% of their render time or more, while the render node's kernel or the coordinator's caps the connection's buffer below the size umbra wants for it. | The kernel's limits raised to that size, on the coordinator's machine and the render node's: `sysctl -w net.core.rmem_max=6250000 net.core.wmem_max=6250000`. |
| `retransmissions` | 1% or more of the TCP segments sent to a render node in the frame, and 100 or more, were sent again. | The commands that find the link's errors: `ethtool -S`, `ip link show` and `tracepath` to the render node. |
| `film-interval` | Keeping a render node's images within a tenth of the coordinator's time needed a film interval beyond a minute, at which it was held: its images took more of the coordinator's time. Its figures are the image's mean `film_seconds`, of which `fold_seconds` folding it, the rest receiving it, the `film_interval_wanted_seconds` and the `render_nodes` it was chosen among; it says whether receiving or folding took most of an image's time. | For a render of several frames, a render farm: the frames split across machines, or smaller clusters, each rendering its own with `--frames=A..B`. For a render of one frame, fewer render nodes joined to `--cluster`: as many as keep the images within a tenth of the coordinator's time. |
| `too-few-passes` | The frame had fewer passes, its products' samples per pixel summed, than devices it fit, and its render took a second or more: some devices had nothing to render. Its figures are the `passes`, the `devices` and the `idle_devices`. | Fewer render nodes joined to `--cluster`: as many as suffice, those of the most devices first, from the devices they announced; or the frames spread over machines with `--frames=A..B` on each. |

A remedy gives a value only when it follows from what umbra measured; when
it depends on what umbra cannot measure, such as a disk's throughput, it
gives the commands that measure it. umbra never changes the system, and
never runs the commands it suggests. Each frame's stats file also carries
the hints that frame fired, under `hints`.

### Exit status

| Status | Meaning |
| --- | --- |
| 0 | Success. |
| 1 | Failure: umbra gave up, and said why on stderr as `fatal:`. |
| 2 | Usage error: an unknown command or option, a bad value, a bad `UMBRA_LOG`, `USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY` other than 1 (see [The environment umbra needs](#the-environment-umbra-needs)), a run directory that holds files and no checkpoint (see [Where a render writes](#where-a-render-writes)), a checkpoint of a render that changed or cannot be read (see [Resuming a render](#resuming-a-render)), several frames into a product without a frame token, or frames or a movie `umbra encode` refuses (see [Making a movie](#making-a-movie)). |
| 75 | A render suspended by SIGTERM or SIGTSTP, its frames in progress in its checkpoint. |
| 130 | A render cancelled by SIGINT, confirmed by a second within 5 seconds. |
| 128 + signal | umbra crashed, and wrote a crash report on stderr (see [When umbra crashes](#when-umbra-crashes)); or, as 131, was ended by SIGQUIT (Ctrl+\\), after writing its threads' stacks (see [Where umbra is working](#where-umbra-is-working)). |

### When umbra crashes

When umbra dies on a fatal signal (SIGSEGV, SIGILL, SIGBUS, SIGFPE or
SIGABRT), it first writes a report on stderr, and only there:

```text
umbra crashed: SIGILL: illegal opcode
  fault address 0xffff8a024444, pc 0xffff8a024444
umbra version 0.1.0 (Release, apple-m2)
stack, innermost first:
  #0 0xffff8a024444 (/opt/umbra/lib/libOpenImageDenoise_device_cpu.so.2.5.1+0x24444)
  ... (callers unknown: the unwinder found no call frame information for this frame)
objects:
  /opt/umbra/lib/libOpenImageDenoise_device_cpu.so.2.5.1
```

The first lines name the signal and its reason, and where it struck; then
come umbra's version and build, and the stack, innermost first, each frame
with the file it lies in, its offset there and the function, with the
frame's offset in it: `umbra::device::SamplePixelFilter()+0x3e`. Function
names leave out their parameters and template arguments (`<>`). A frame of
a library that keeps no symbols has no function, or only the one the
library exports around it. Code built without call frame information, as
some of the denoiser's is, ends the stack at its frame, as above. With the
build ID and the offsets, umbra's developers find the file and line of
each frame. Copy the whole report into a bug report. Then umbra dies of the signal as it would without the
report: the shell says so (`Illegal instruction (core dumped)`), the exit
status is 128 + the signal, and a render's run is left failed and
resumable by running it again.

### Where umbra is working

To see where a running umbra is working, a render that seems stuck or
slower than it should be, say, send it SIGUSR1. It writes the stacks of all
its threads on stderr, and only there, then carries on as if nothing had
happened:

```sh
kill -USR1 <pid>
pkill -USR1 -x umbra    # every umbra of the machine, a container's included
```

```text
umbra 0.1.0 (Release, apple-m2): stacks of 14 threads on SIGUSR1, pid 4242, 12:03:41 UTC
thread 4242 (umbra):
  #0 0xffff8a1b2c3c (/usr/lib/aarch64-linux-gnu/libc.so.6+0x95aac)
  #1 0xffff8a1b5f1f (/usr/lib/aarch64-linux-gnu/libc.so.6+0x98f1f) pthread_cond_wait+0x1ff
  #2 0xffff8a3c1a7b (/opt/umbra/lib/libc++.so.1+0xa1a7b) std::__1::condition_variable::wait()+0x1b
  #3 0xaaaab1c2d3e3 (/opt/umbra/bin/umbra+0x1d3e3) umbra::delegate::internal::(anonymous namespace)::FrameSchedule::AwaitLeft()+0x64
  ...
thread 4250 (tbb-worker-3):
  #0 0xffff7e123456 (/opt/umbra/lib/libOpenImageDenoise_device_cpu.so.2.5.1+0x24448)
  ...
thread 4261 (accept): no answer
objects:
  /usr/lib/aarch64-linux-gnu/libc.so.6 build ID a2f2...
  /opt/umbra/bin/umbra build ID 3f9a...
```

The first line gives umbra's version and build, the number of threads, the
process and the time, in UTC. Then comes each thread, with its ID, its name,
after what it does (`accept`, `progress`, `tbb-worker-3`, as `top -H` shows
them too), and its stack, innermost first, each frame with its function, as
in a crash report. A thread that does not answer within three seconds is
listed with `no answer`. A snapshot is one moment: send SIGUSR1 again a
little later to see whether the threads have moved.

In the terminal, Ctrl+\ (SIGQUIT) writes the same report, then ends umbra:
it dies of SIGQUIT, with a core dump, and the shell's exit status is 131.
Ctrl+\ is the way to end a umbra that no longer answers Ctrl+C, and its
report tells where it hung; copy it into a bug report.

## penumbra, umbra's render farm

penumbra renders the frames of a scene across many machines. A **job** is
a scene and the options of `umbra render` that choose its frames and where
they go; penumbra splits it into **tasks** of a few consecutive frames
each, and every task is one run of `umbra render --frames=a..b` in a run
directory of its own. The **engine**, one per farm, holds the queue, first
in, first out, by job then by frame. An **agent** on every **host** asks
it for work and runs each task as a container of umbra's release image,
one task per host at a time; each container it starts is an
**invocation** of the task. The command line, `penumbra`, submits and
follows jobs from the users' machines.

penumbra is released with umbra and has its version: the engine and the
agents run the `ghcr.io/sergioffpc/penumbra:X.Y.Z` image, and the command
line is a wheel among the assets of umbra's GitHub Release.

### What a farm needs

- **Shared mounts**: the scenes and the run directories live on file
  systems that every host and every submitting machine mounts at the same
  paths, such as `/mnt/shots` and `/mnt/renders`. penumbra refuses a scene
  or a root outside them, and a host that lacks one takes no work.
- **The engine's machine**: podman, and a port, 8740, that every host and
  user reaches. Its database and the invocations' output live in a volume.
- **Each host**: Linux with podman, a user of its own for the farm, whose
  rootless podman runs the agent and the tasks, and, for its GPUs, the
  NVIDIA driver with its CDI specification
  (`sudo nvidia-ctk cdi generate --output=/etc/cdi/nvidia.yaml`).
- **Each submitting machine**: podman, which checks each job in umbra's
  image before it is queued, and Python 3.14 with pipx for the command
  line.
- **The farm token**, a secret that the engine, the agents and the users
  share. Without it the engine answers nothing.

The engine speaks plain HTTP: keep it on the farm's network, or put a proxy
with TLS in front of it.

### Making the farm token

Make it once, and copy it to every machine as a file that only its owner
can read; penumbra refuses one that others can read:

```sh
mkdir -p ~/.config/penumbra
(umask 077 && openssl rand -hex 32 >~/.config/penumbra/token)
```

The command line reads it from `PENUMBRA_TOKEN`, or the file
`PENUMBRA_TOKEN_FILE` names, or `~/.config/penumbra/token`. The engine and
the agents, which run as containers, take it as a podman secret:

```sh
podman secret create penumbra-token ~/.config/penumbra/token
```

### Starting the engine

The engine reads `/etc/penumbra/engine.toml`, where every key has a
default; a farm sets at least its image and its mounts:

```toml
image = "ghcr.io/sergioffpc/umbra:X.Y.Z"   # the farm's current umbra image
mounts = ["/mnt/renders", "/mnt/shots"]    # the farm's shared mounts
# database = "sqlite:////var/lib/penumbra/penumbra.db"   # or PostgreSQL
# listen = "0.0.0.0:8740"
# grace = 300        # seconds between SIGTERM and SIGKILL of a stopped task
# heartbeat = 10     # H: seconds between two heartbeats of an agent
# fence = 60         # F: an agent cut off this long stops its task
# loss = 420         # L: a host silent this long loses its task
# retries = 2        # retries of a task that failed with 1 or a signal
# quarantine = 3     # K: faults of a host in a row that take it out
# retention = 604800 # seconds a finished job is kept: 7 days
```

L must be longer than F, H and the grace period together, so that a host cut
off from the engine has stopped writing before its task runs elsewhere: the
engine refuses a configuration where it is not. Then:

```sh
podman run -d --name penumbra-engine --restart=always -p 8740:8740 \
  -v penumbra:/var/lib/penumbra \
  -v "$PWD/engine.toml:/etc/penumbra/engine.toml:ro" \
  --secret penumbra-token,type=env,target=PENUMBRA_TOKEN \
  ghcr.io/sergioffpc/penumbra:X.Y.Z engine
```

Upgrading the farm's image, by changing `image` and restarting the engine,
takes effect for the jobs rendered after it: each job keeps the digest it
was rendered with, its resumes included.

### Starting an agent on each host

As the farm's user on the host, start its podman socket, then the agent,
which reaches the engine and the socket, sees the farm's mounts and the
GPUs, and introduces the host under its name:

```sh
systemctl --user enable --now podman.socket
podman run -d --name penumbra-agent --restart=always --network=host \
  --user=0:0 --hostname="$(hostname)" \
  -v "$XDG_RUNTIME_DIR/podman/podman.sock:/run/podman/podman.sock" \
  -v /mnt/renders:/mnt/renders -v /mnt/shots:/mnt/shots \
  --device nvidia.com/gpu=all \
  --secret penumbra-token,type=env,target=PENUMBRA_TOKEN \
  ghcr.io/sergioffpc/penumbra:X.Y.Z \
  agent --engine=http://engine.example:8740 \
  --podman=unix:///run/podman/podman.sock
```

Leave out `--device` on a host without a GPU. Rootless podman maps the
container's root to the farm's user, so the files the tasks write on the
mounts are that user's. The agent and the engine must be of one version:
the engine refuses an agent of another, naming both. On `podman stop
penumbra-agent`, give it the grace period (`-t 300`): the agent stops its
task, which suspends to its checkpoint, and the task is queued again.

### Installing the command line

```sh
pipx install https://github.com/sergioffpc/umbra/releases/download/vX.Y.Z/penumbra-X.Y.Z-py3-none-any.whl
export PENUMBRA_ENGINE=http://engine.example:8740
mkdir -p ~/.local/share/bash-completion/completions
penumbra completion bash >~/.local/share/bash-completion/completions/penumbra
```

### Rendering a job

```sh
penumbra render /mnt/shots/shot010.usda --frames=1..240 --chunk=8 \
  --root=/mnt/renders
```

`penumbra render` takes the options of `umbra render` that choose the
frames and where they go, `--frames`, `--step`, `--settings` and
`--root`, and:

- refuses a scene or a root outside the farm's mounts;
- resolves the farm's image, or `--image`, to its digest, and runs
  `umbra render --dry-run` in it (see
  [Checking a render without rendering it](#checking-a-render-without-rendering-it)):
  a scene, settings or frames that umbra refuses refuse the job, with
  umbra's message;
- splits the frames into tasks of `--chunk` frames, 1 by default, named
  as umbra names their run directories, `1-8`, `9-16`, …, or `1-15x2`
  with a step;
- reads each task's run directory: a task with no checkpoint and a
  `stats.<frame>.json` for each of its frames completed already and is not
  queued; one with a checkpoint resumes; one missing or empty starts; one
  holding anything else refuses the job, naming each such directory, to
  be removed;
- queues the rest, and prints the job's id.

The engine refuses a job whose run directories belong to a job still in
the queue. `--name` names the job, `<scene>/<settings>` by default. With
`--wait`, `penumbra render` waits for the job and exits as `umbra render`
would: 0 when every task completed, 75 when it was stopped, 1 when a task
failed, 2 when the job was refused.

A host runs each task, and its exit status decides what comes next:

| umbra's exit status | The task |
| --- | --- |
| 0 | completed |
| 75 | suspended: queued again, first of its job |
| 1, or a signal | queued again, up to `retries` times, then failed |
| 2 | failed: a usage error, which a retry repeats |
| 130 | cancelled, by someone on its host |

A host that sends no heartbeat for L seconds loses its task, which is
queued again. A host that cannot pull a job's image or start its container
K times in a row is quarantined, and takes no work until it is enabled.

### Following a job

```sh
penumbra status            # the jobs: their state, tasks done and failed
penumbra status 12         # the tasks of job 12, their host and attempts
penumbra log 12            # the invocations of job 12
penumbra log 12/1-8        # each invocation of task 1-8, and its output
penumbra log -f 12         # job 12's output as it comes; every job without one
```

`penumbra log -f` prefixes each line with its job, task and host, one
color per job, and the engine's events, a task done, retried or lost, with
`penumbra`; `--no-color`, `NO_COLOR` or output that is not a terminal
leaves the colors out. The engine forgets a finished job, with its
output, after the retention period; the run directories stay.

### Stopping and resuming a job

```sh
penumbra stop 12           # every task of job 12
penumbra stop 12/1-8       # one task
```

Each running task receives SIGTERM, writes its checkpoint and exits with
75; the others leave the queue. Nothing is deleted: rendering the job again
with the same options and `--chunk` resumes it where it stopped, as its run
directories decide, and leaves out the tasks that completed.

### Taking a host out

```sh
penumbra host                  # the hosts, their state, task and resources
penumbra host disable gpu07    # takes no more tasks; the one it runs ends
penumbra host enable gpu07     # back in the farm, out of quarantine too
```

### Scripting the farm: the HTTP API

Everything the command line does to the engine, a script can do through
its public HTTP API, which the command line itself uses. The engine
describes it at `http://engine.example:8740/openapi.json`, an OpenAPI
document, and shows it as a page at `/docs`; both are served without the
farm token. Every call under `/api/v1` needs it, as a bearer token:

```sh
export PENUMBRA_ENGINE=http://engine.example:8740
TOKEN=$(cat ~/.config/penumbra/token)
api() { curl -sS -H "Authorization: Bearer ${TOKEN}" "$@"; }
api "${PENUMBRA_ENGINE}/api/v1/farm"
# {"version":"X.Y.Z","image":"ghcr.io/sergioffpc/umbra:X.Y.Z","mounts":["/mnt/renders","/mnt/shots"]}
```

**What a client checks before it renders a job.** The engine takes a job
already resolved and never checks it against the files: that is what
`penumbra render` does before it submits, and a script that submits must do
it too. A job that skips it queues tasks that fail at once with umbra's
usage error, exit status 2.

1. The scene and the root are absolute and inside the farm's `mounts`.
2. The image is pinned by digest, `<repository>@sha256:<digest>`: the
   farm's `image`, or another, pulled and resolved, such as with
   `podman image inspect --format '{{index .RepoDigests 0}}'`.
3. `umbra render --dry-run` in that image, with the farm's mounts at the
   same paths, accepts the scene, settings and frames, and prints its run
   directories' parent and time codes (see
   [Checking a render without rendering it](#checking-a-render-without-rendering-it)).
4. The time codes are split into tasks of consecutive frames, each named
   as umbra names its run directory, `<a>-<b>` or `<a>-<b>x<step>`, its
   `directory` that parent joined with its name.
5. Each task's run directory is read: a task with no checkpoint and a
   `stats.<frame>.json` for each of its frames completed, and is left out;
   one with a checkpoint, or missing or empty, is submitted; one holding
   anything else is not rendered until it is removed.

**Render a resolved job.** The engine answers 201 with the job, its `id`
among it:

```sh
api -X POST -H 'Content-Type: application/json' \
  "${PENUMBRA_ENGINE}/api/v1/jobs" -d @- <<'JSON'
{
  "name": "shot010/final",
  "user": "ana",
  "scene": "/mnt/shots/shot010.usda",
  "settings": null,
  "root": "/mnt/renders",
  "image": "ghcr.io/sergioffpc/umbra@sha256:…",
  "tasks": [
    {"name": "1-8", "first": 1, "last": 8, "step": 1,
     "directory": "/mnt/renders/shot010/final/1-8"},
    {"name": "9-16", "first": 9, "last": 16, "step": 1,
     "directory": "/mnt/renders/shot010/final/9-16"}
  ]
}
JSON
```

**Follow its status and its output:**

```sh
api "${PENUMBRA_ENGINE}/api/v1/jobs"                  # every job
api "${PENUMBRA_ENGINE}/api/v1/jobs/12"               # job 12 with its tasks
api "${PENUMBRA_ENGINE}/api/v1/jobs/12/tasks/1-8"     # one task
api "${PENUMBRA_ENGINE}/api/v1/jobs/12/invocations"   # its invocations
api "${PENUMBRA_ENGINE}/api/v1/invocations/31/output" # one's output, as text
api -N "${PENUMBRA_ENGINE}/api/v1/output?job=12"      # its output as it comes
```

A job's `state` is `queued`, `running`, `completed`, `failed` or
`stopped`; a task's also `cancelled`. `/output` streams one JSON object per
line from the moment of the call, until the client closes it: an
invocation's line, `"kind": "output"`, with its `job`, `task`, `host` and
`invocation`, or an event of the engine's, `"kind": "event"`. Without
`job`, it streams the whole farm; `job` may be given more than once.

**Stop it, or one task**, which suspends what runs and takes the rest out
of the queue:

```sh
api -X POST "${PENUMBRA_ENGINE}/api/v1/jobs/12/stop"
api -X POST "${PENUMBRA_ENGINE}/api/v1/jobs/12/tasks/1-8/stop"
```

**Take a host out, and back:**

```sh
api "${PENUMBRA_ENGINE}/api/v1/hosts"
api -X POST "${PENUMBRA_ENGINE}/api/v1/hosts/gpu07/disable"
api -X POST "${PENUMBRA_ENGINE}/api/v1/hosts/gpu07/enable"
```

**Errors.** Every error is one JSON shape, whose message a person can
read, as the command line prints it:
`{"error": {"status": 409, "message": "job 12 is completed: nothing to stop"}}`.

| Status | Means |
| --- | --- |
| 401 | the farm token is missing, or is not the farm's |
| 404 | no such job, task, invocation or host |
| 409 | the farm's state refuses it: a job whose run directories belong to a job still in the queue, a job or task with nothing to stop, a host disabled or enabled already |
| 422 | the request breaks the API's models: a field missing, unknown or out of range, or two tasks of a job with one name or one run directory |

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
  `disableMotionBlur` and `disableDepthOfField` are honoured.
- **Render products**: each is written as the OpenEXR file its
  `productName` names (`.exr` only), relative to the run directory (see
  [Where a render writes](#where-a-render-writes)) unless absolute, its
  directories created. `$F`, `$F4` and `$FF` in the name expand to the
  frame, whole, zero-padded to 4 digits, or exact. Settings with no product
  render one, `<scene>.<frame>.exr` (`<scene>.exr` at the default time),
  with its color.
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
- **Lights**: UsdLux sphere, rect, disk, cylinder, distant and dome lights,
  dome portals, emissive meshes (MeshLightAPI), light textures, color
  temperature and IES profiles with their TILT data. Light filters, light
  linking, shadow controls, `diffuse` and `specular`, `shaping:focus`,
  `shaping:cone:softness` and `shaping:ies:angleScale` are ignored, with a
  warning.
- **Materials**: MaterialX and UsdPreviewSurface networks, and OSL shaders
  (`.oso`), with their textures read in their color space. A mesh with no
  material renders with its `displayColor`, or as 18% gray; so does a
  material that umbra cannot translate, with a warning.
- **Cameras**: perspective and orthographic, with their lens (focal length,
  aperture, f-stop and focus distance), physical exposure and shutter; prims
  that move within the shutter are sampled over it.
- **Frames**: `--frames` and `--step` choose the time codes; by default, the
  stage's start to end time codes.

## Contributing

To develop umbra, read [CONTRIBUTING.md](CONTRIBUTING.md) and
[docs/architecture.md](docs/architecture.md), and follow the
[Code of Conduct](CODE_OF_CONDUCT.md). How umbra is run and who decides is
in [GOVERNANCE.md](GOVERNANCE.md), and where it is going in
[ROADMAP.md](ROADMAP.md). What you can and cannot expect of umbra's security
is in [docs/security.md](docs/security.md); report security vulnerabilities
as described in [SECURITY.md](SECURITY.md). Notable changes are listed in
[CHANGELOG.md](CHANGELOG.md).

## License

Copyright The Umbra Authors. Licensed under the
[Apache License, Version 2.0](LICENSE). See [NOTICE](NOTICE) and
[AUTHORS](AUTHORS).
