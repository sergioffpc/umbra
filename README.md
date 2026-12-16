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
on every NUMA node of the machine at once, or on the ones you choose, and you
can watch the frames clear up, pass by pass, in
[tev](https://github.com/Tom94/tev). Its lights behave as real lights do:
every light lights everything, and the artistic controls USD offers (light
linking, diffuse and specular multipliers, …) are ignored, with a warning.

How umbra works inside is described in
[docs/architecture.md](docs/architecture.md).

## Contents

- [About this project](#about-this-project)
- [Status](#status)
- [Install](#install)
  - [On a Mac](#on-a-mac)
  - [Verify the image](#verify-the-image)
- [Usage](#usage)
- [penumbra, umbra's render farm](#penumbra-umbras-render-farm)
- [Contributing](#contributing)
- [License](#license)

## About this project

Umbra's code is written entirely by artificial intelligence, with
[Claude](https://claude.ai). The project explores what AI can do in building a
ray tracer, and it is a way to teach and learn how a ray tracer works and
which algorithms are the most recent. It does not compete with ray tracers
written by hand: the aim is to understand how a production-level ray tracer
works, applying my own ideas, without spending years developing it.

## Status

Umbra is pre-1.0 and under active development. It reads a scene, commits it
to its devices, and writes the render products, denoised color included. It
renders light as it bounces from surface to surface:

- **Light goes from a light to the camera by way of any number of surfaces.**
  A ceiling above its lamp is lit by the floor. A path ends where it meets a
  light, or at random once it carries little light.
- **Sphere, rect, disk and cylinder lights light the scene.** Distant lights,
  dome lights and mesh lights light nothing, and Umbra warns of them.
- **Every surface is matte**, in the base color of its material: the diffuse
  color of a UsdPreviewSurface, or the base color of a standard or OpenPBR
  surface. A base color that is textured, or read from a primvar such as
  `displayColor`, renders as 18% gray.
- **CPU devices render.** GPU devices compute no light, so a render leaves them
  out, with a warning.

**Until 1.0.0, any release may break compatibility**: breaking changes bump the
minor version.

## Install

Each release of Umbra is a container image, `ghcr.io/sergioffpc/umbra`,
tagged `X.Y.Z`, `X.Y`, `X` and `latest`. Each tag names a manifest list of
two platform images, and `podman run` pulls the one of the machine's
architecture:

| Platform | CPUs | Devices |
| --- | --- | --- |
| `linux/amd64` | x86-64 with AVX2, FMA and BMI2 (`x86-64-v3`) | CPUs and NVIDIA GPUs |
| `linux/arm64` | Armv8.2-A with FP16, DotProd and RCPC (`-march=armv8.2-a+fp16+dotprod+rcpc`): Apple M1 and later, Ampere Altra, AWS Graviton2 and later, NVIDIA Grace | CPUs and NVIDIA GPUs |

The Neoverse N1 has every feature the arm64 image needs: an older arm64
CPU, such as the Cortex-A72 of AWS Graviton and the Raspberry Pi 4, lacks
some, and umbra stops on it with a fatal error that names what is
missing. Both images carry the GPU module: an
arm64 server or workstation with an NVIDIA GPU, such as an Ampere Altra with
an RTX 50 series card, lists it as an amd64 machine does. A Mac has no
NVIDIA GPU, so there `umbra devices` lists CPU devices only. Both images run
natively, never under emulation. The entrypoint is `umbra`, which runs as
user and group 65532 in `/work`, the directory to mount scenes and outputs
on.

On rootless Podman, the image's user, UID 65532, is one of your subordinate
UIDs on the host, so it cannot write to a directory of yours mounted on
`/work`. `--userns=keep-id:uid=65532,gid=65532` maps your own user to it
instead, and umbra's outputs belong to you:

```sh
podman run --rm ghcr.io/sergioffpc/umbra:latest devices
podman run --rm -t --userns=keep-id:uid=65532,gid=65532 -v "$PWD:/work:z" \
  ghcr.io/sergioffpc/umbra:latest render scene.usda
```

`-t` gives the container a terminal, on which umbra redraws its progress line
in place; without it, umbra prints a new line at every 10%. On SELinux
hosts, `:z` relabels the mounted directory so the container can read it:
run the command from the directory of your scenes, never from your home
directory.

On a host with an NVIDIA GPU, amd64 or arm64, with the NVIDIA Container
Toolkit installed, `--device nvidia.com/gpu=all` gives the container the
GPUs and their driver. `umbra devices` then lists them, and renders run on the
CPU devices alone:

```sh
podman run --rm -t --device nvidia.com/gpu=all \
  ghcr.io/sergioffpc/umbra:latest devices
```

On a machine with several NUMA nodes, each CPU device keeps its memory on its
node by binding the memory policy of its threads, which the container's
default seccomp profile allows only with `--cap-add SYS_NICE`. Without it,
umbra warns once per device and renders with its memory where the kernel
places it.

To list the published tags (Podman shows at most 25 unless `--limit` says
otherwise):

```sh
podman search --list-tags --limit 100 ghcr.io/sergioffpc/umbra
```

### On a Mac

On a Mac with Apple M1 or later, Podman runs the arm64 image natively in its
Linux virtual machine, without Rosetta. Give the machine most of the Mac's
cores and memory, then run umbra from the directory of your scenes:

```sh
podman machine init --cpus <cores> --memory <MiB>
podman machine start
podman run --rm ghcr.io/sergioffpc/umbra:latest devices
podman run --rm -t --userns=keep-id:uid=65532,gid=65532 -v "$PWD:/work" \
  ghcr.io/sergioffpc/umbra:latest render scene.usda
```

`devices` lists the CPU device of the machine, and no GPU. The image Podman
pulled is the arm64 one:

```sh
podman image inspect --format '{{.Architecture}}' \
  ghcr.io/sergioffpc/umbra:latest    # arm64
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
cosign verify ghcr.io/sergioffpc/umbra:latest \
  --certificate-identity-regexp \
  '^https://github\.com/sergioffpc/umbra/\.github/workflows/release\.yml@refs/tags/v' \
  --certificate-oidc-issuer https://token.actions.githubusercontent.com
```

and its build provenance, with the [GitHub CLI](https://cli.github.com/):

```sh
gh attestation verify oci://ghcr.io/sergioffpc/umbra:latest \
  --repo sergioffpc/umbra
```

A platform image is verified by its digest, which the manifest list names
for each platform:

```sh
podman manifest inspect ghcr.io/sergioffpc/umbra:latest
```

prints, in each entry of `manifests`, the platform image's `digest` and its
`platform`, `linux/amd64` or `linux/arm64`. With that digest, check the
platform image's signature, its build provenance and its SBOM:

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
`renders/cornell_box/final/default/cornell_box.exr`:

```sh
umbra render examples/cornell_box.usda
```

How to use umbra, task by task, is in
[apps/umbra/README.md](apps/umbra/README.md), whose
[contents](apps/umbra/README.md#contents) list the tasks: from rendering a
scene, choosing its devices and its frames, to clusters, movies, reports
and exit statuses.
What umbra renders of a USD stage, and what it ignores, is in the manual's
[Preparing a scene](apps/umbra/README.md#preparing-a-scene).

## penumbra, umbra's render farm

penumbra renders the frames of a scene across many machines: it splits a
job into tasks of a few consecutive frames, queues them, and runs each as a
container of umbra's release image on the farm's hosts. It is released with
umbra and has its version. How to set up a farm and render on it is in
[apps/penumbra/README.md](apps/penumbra/README.md), whose
[contents](apps/penumbra/README.md#contents) list the steps.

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
