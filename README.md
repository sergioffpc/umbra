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
| `linux/arm64` | Armv8.2-A with FP16, DotProd and RCPC (`-march=armv8.2-a+fp16+dotprod+rcpc`): Apple M1 and later, Ampere Altra, AWS Graviton2 and later, NVIDIA Grace | CPUs and NVIDIA GPUs |

The arm64 image needs Armv8.2-A with FP16, DotProd and RCPC, which the
Neoverse N1 has: an older arm64 CPU, such as the Cortex-A72 of AWS Graviton and the Raspberry Pi 4,
lacks some, and umbra stops on it with a fatal error that names what is
missing. Both images carry the GPU module: an arm64 server or workstation
with an NVIDIA GPU, such as an Ampere Altra with an RTX 50 series card,
renders on it as an amd64 machine does. A Mac has no NVIDIA GPU, so there
`umbra devices` lists CPU devices only. Both images run natively, never
under emulation. The entrypoint is `umbra`, which runs as user and group
65532 in `/work`, the directory to mount scenes and outputs on:

```sh
docker run --rm -v "$PWD:/work" ghcr.io/sergioffpc/umbra:X.Y.Z devices
docker run --rm -v "$PWD:/work" ghcr.io/sergioffpc/umbra:X.Y.Z \
  render scene.usda
```

On a host with an NVIDIA GPU, amd64 or arm64, with the NVIDIA Container
Toolkit installed, `--gpus all` gives the container the GPU and its driver:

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

On a Mac with Apple M1 or later, Podman runs the arm64 image natively in its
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
one. The repository's reference scene, the Cornell box, renders into
`renders/cornell_box/final/cornell_box.exr`:

```sh
umbra render examples/cornell_box.usda
```

How to use umbra, task by task, is in
[apps/umbra/README.md](apps/umbra/README.md):

- [The environment umbra needs](apps/umbra/README.md#the-environment-umbra-needs)
- [Completing commands in bash](apps/umbra/README.md#completing-commands-in-bash)
- [Rendering a scene](apps/umbra/README.md#rendering-a-scene)
- [Where a render writes](apps/umbra/README.md#where-a-render-writes)
- [Choosing the devices](apps/umbra/README.md#choosing-the-devices)
- [Rendering a range of frames](apps/umbra/README.md#rendering-a-range-of-frames)
- [Checking a render without rendering it](apps/umbra/README.md#checking-a-render-without-rendering-it)
- [Making a movie](apps/umbra/README.md#making-a-movie)
- [Watching a render](apps/umbra/README.md#watching-a-render)
- [Suspending and cancelling a render](apps/umbra/README.md#suspending-and-cancelling-a-render)
- [Resuming a render](apps/umbra/README.md#resuming-a-render)
- [Running umbra on a farm](apps/umbra/README.md#running-umbra-on-a-farm)
- [Clusters](apps/umbra/README.md#clusters)
- [Messages and logging](apps/umbra/README.md#messages-and-logging)
- [Reporting a render's figures](apps/umbra/README.md#reporting-a-renders-figures)
- [Hints at the end of a run](apps/umbra/README.md#hints-at-the-end-of-a-run)
- [Exit status](apps/umbra/README.md#exit-status)
- [When umbra crashes](apps/umbra/README.md#when-umbra-crashes)
- [Where umbra is working](apps/umbra/README.md#where-umbra-is-working)

## penumbra, umbra's render farm

penumbra renders the frames of a scene across many machines: it splits a
job into tasks of a few consecutive frames, queues them, and runs each as a
container of umbra's release image on the farm's hosts. It is released with
umbra and has its version. How to set up a farm and render on it is in
[apps/penumbra/README.md](apps/penumbra/README.md):

- [What a farm needs](apps/penumbra/README.md#what-a-farm-needs)
- [Making the farm token](apps/penumbra/README.md#making-the-farm-token)
- [Starting the engine](apps/penumbra/README.md#starting-the-engine)
- [Starting an agent on each host](apps/penumbra/README.md#starting-an-agent-on-each-host)
- [Installing the command line](apps/penumbra/README.md#installing-the-command-line)
- [Rendering a job](apps/penumbra/README.md#rendering-a-job)
- [Following a job](apps/penumbra/README.md#following-a-job)
- [Stopping and resuming a job](apps/penumbra/README.md#stopping-and-resuming-a-job)
- [Taking a host out](apps/penumbra/README.md#taking-a-host-out)
- [Scripting the farm: the HTTP API](apps/penumbra/README.md#scripting-the-farm-the-http-api)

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
  [Where a render writes](apps/umbra/README.md#where-a-render-writes))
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
