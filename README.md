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
line. You give it a USD stage. Umbra renders the render products that the
stage's render settings describe, frame by frame. It writes each product as
an OpenEXR file, with its color, albedo, normals, depth and denoised color.

![The Cornell box, rendered by umbra](docs/images/cornell_box.png)

The Cornell box of [examples/cornell_box.usda](examples/cornell_box.usda),
as umbra 0.5.0 renders it on the CPU. It shows 256 samples per pixel,
denoised. The red and green walls tint the blocks and the floor: the light
bounces from surface to surface. The rect light on the ceiling casts soft
shadows. The PNG is the denoised color, through the ACES 2.0 SDR view for
sRGB.

Umbra renders on every NUMA node of the machine at once, or on the ones you
choose. You can watch the frames clear up, pass by pass, in
[tev](https://github.com/Tom94/tev). Umbra's lights behave as real lights
do: every light lights everything. Umbra ignores the artistic controls that
USD offers, such as light linking and diffuse and specular multipliers. It
warns of each one.

[docs/architecture.md](docs/architecture.md) describes how umbra works
inside.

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

Artificial intelligence writes all of Umbra's code, with
[Claude](https://claude.ai). The project explores what AI can do in building
a ray tracer. It is also a way to teach and learn how a ray tracer works,
and which algorithms are the most recent. Umbra does not compete with ray
tracers written by hand. The aim is to understand how a production-level ray
tracer works, applying my own ideas, without spending years developing it.

## Status

Umbra is pre-1.0. It reads a scene, commits it to its devices, and writes
the render products, denoised color included. Umbra renders light as it
bounces from surface to surface:

- **Light goes from a light to the camera by way of any number of surfaces.**
  The floor lights a ceiling above its lamp. A path ends where it meets a
  light, or at random once it carries little light.
- **Sphere, rect, disk, cylinder, distant and dome lights light the scene.**
  A sphere light with `treatAsPoint` is a point light, and a cone makes it a
  spot. A dome emits its color alone, without its texture. Mesh lights light
  nothing. Umbra warns of both.
- **Every surface is matte**, in the base color of its material. That is the
  diffuse color of a UsdPreviewSurface, or the base color of a standard or
  OpenPBR surface. A base color that is textured renders as 18% gray. So does
  a base color read from a primvar such as `displayColor`.
- **CPU devices render.** GPU devices compute no light. A render leaves them
  out, with a warning.

**Until 1.0.0, any release may break compatibility.** A breaking change bumps
the minor version.

## Install

Each release of Umbra is a container image, `ghcr.io/sergioffpc/umbra`. Its
tags are `X.Y.Z`, `X.Y`, `X` and `latest`. Each tag names a manifest list of
two platform images. `podman run` pulls the one of the machine's
architecture:

| Platform | CPUs | Devices |
| --- | --- | --- |
| `linux/amd64` | x86-64 with AVX2, FMA and BMI2 (`x86-64-v3`) | CPUs and NVIDIA GPUs |
| `linux/arm64` | Armv8.2-A with FP16, DotProd and RCPC (`-march=armv8.2-a+fp16+dotprod+rcpc`): Apple M1 and later, Ampere Altra, AWS Graviton2 and later, NVIDIA Grace | CPUs and NVIDIA GPUs |

The Neoverse N1 has every feature the arm64 image needs. An older arm64 CPU
lacks some, such as the Cortex-A72 of AWS Graviton and the Raspberry Pi 4.
On such a CPU, umbra stops with a fatal error that names what is missing.

Both images carry the GPU module. An arm64 machine with an NVIDIA GPU lists
the GPU as an amd64 machine does. An Ampere Altra with an RTX 50 series card
is one such machine. A Mac has no NVIDIA GPU, so there `umbra devices` lists
CPU devices only. Both images run natively, never under emulation.

The entrypoint is `umbra`. It runs as user and group 65532, in `/work`. You
mount your scenes and outputs on `/work`.

On rootless Podman, the image's user, UID 65532, is one of your subordinate
UIDs on the host. That user cannot write to a directory of yours mounted on
`/work`. `--userns=keep-id:uid=65532,gid=65532` maps your own user to it
instead, and umbra's outputs belong to you:

```sh
podman run --rm ghcr.io/sergioffpc/umbra:latest devices
podman run --rm -t --userns=keep-id:uid=65532,gid=65532 -v "$PWD:/work:z" \
  ghcr.io/sergioffpc/umbra:latest render scene.usda
```

`-t` gives the container a terminal. On a terminal, umbra redraws its
progress line in place. Without one, umbra prints a new line at every 10%.
On SELinux hosts, `:z` relabels the mounted directory so the container can
read it. Run the command from the directory of your scenes, never from your
home directory.

A host may have an NVIDIA GPU and the NVIDIA Container Toolkit, on amd64 or
arm64. There, `--device nvidia.com/gpu=all` gives the container the GPUs and
their driver. `umbra devices` then lists the GPUs. Renders still run on the
CPU devices alone:

```sh
podman run --rm -t --device nvidia.com/gpu=all \
  ghcr.io/sergioffpc/umbra:latest devices
```

A machine may have several NUMA nodes. There, each CPU device keeps its
memory on its own node, by binding the memory policy of its threads. The
container's default seccomp profile allows that binding only with
`--cap-add SYS_NICE`. Without it, umbra warns once per device. The kernel
then places each device's memory.

To list the published tags, run the command below. Podman shows at most 25
tags unless `--limit` says otherwise:

```sh
podman search --list-tags --limit 100 ghcr.io/sergioffpc/umbra
```

### On a Mac

On a Mac with Apple M1 or later, Podman runs the arm64 image natively in its
Linux virtual machine, without Rosetta. Give the virtual machine most of the
Mac's cores and memory. Then run umbra from the directory of your scenes:

```sh
podman machine init --cpus <cores> --memory <MiB>
podman machine start
podman run --rm ghcr.io/sergioffpc/umbra:latest devices
podman run --rm -t --userns=keep-id:uid=65532,gid=65532 -v "$PWD:/work" \
  ghcr.io/sergioffpc/umbra:latest render scene.usda
```

`devices` lists the CPU device of the machine, and no GPU. Podman pulled the
arm64 image:

```sh
podman image inspect --format '{{.Architecture}}' \
  ghcr.io/sergioffpc/umbra:latest    # arm64
```

The image holds the license texts of Umbra and of every component in it, in
`/opt/umbra/share/licenses/`. It holds the copyright file of each Ubuntu
package in `/usr/share/doc/<package>/`.

FFmpeg's libraries are `libavcodec`, `libavformat` and `libavutil`, in
`/opt/umbra/lib/`. They are under the LGPL 2.1 or later, so you may replace
them with your own build. Their source, with the script that configured it,
is in `/opt/umbra/share/source/FFmpeg.tar.gz`.

### Verify the image

The release workflow signs the image with cosign, keyless, under its own
identity. It also attests the image's SLSA build provenance. Both cover the
manifest list that the tags name, and each platform image in it. Each
platform image also carries the attestation of its SPDX SBOM.

To check the signature of the manifest list, with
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

You verify a platform image by its digest. The manifest list names the
digest of each platform:

```sh
podman manifest inspect ghcr.io/sergioffpc/umbra:latest
```

prints each entry of `manifests`. An entry holds the platform image's
`digest` and its `platform`, `linux/amd64` or `linux/arm64`. With that
digest, check the platform image's signature, build provenance and SBOM:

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

The SBOM of a platform image lists three things:

- its Ubuntu packages, with their versions and architecture;
- Umbra;
- the third-party components built into it, with their versions and
  licenses.

The [GitHub Release](https://github.com/sergioffpc/umbra/releases) of each
version carries its release notes and these Sigstore bundles:

- for the manifest list, its build provenance (`umbra-X.Y.Z.intoto.jsonl`)
  and its signature (`umbra-X.Y.Z.sigstore.json`);
- for each platform image, `amd64` and `arm64`, its build provenance
  (`umbra-X.Y.Z-<arch>.intoto.jsonl`), its signature
  (`umbra-X.Y.Z-<arch>.sigstore.json`) and its SBOM
  (`umbra-X.Y.Z-<arch>.spdx.json`).

## Usage

`umbra help` lists the commands. `umbra help <command>` lists every option
of one command. The repository's reference scene, the Cornell box, renders
into `renders/cornell_box/final/default/cornell_box.exr`:

```sh
umbra render examples/cornell_box.usda
```

The manual, [apps/umbra/README.md](apps/umbra/README.md), shows how to use
umbra task by task. Its [contents](apps/umbra/README.md#contents) list the
tasks. They go from rendering a scene and choosing its devices and frames,
to clusters, movies, reports and exit statuses. The manual's
[Preparing a scene](apps/umbra/README.md#preparing-a-scene) says what umbra
renders of a USD stage, and what it ignores.

## penumbra, umbra's render farm

penumbra renders the frames of a scene across many machines. It splits a
job into tasks of a few consecutive frames, and queues them. It runs each
task as a container of umbra's release image, on one of the farm's hosts.
penumbra is released with umbra, under the same version.
[apps/penumbra/README.md](apps/penumbra/README.md) shows how to set up a
farm and render on it. Its [contents](apps/penumbra/README.md#contents) list
the steps.

## Contributing

To develop umbra, read [CONTRIBUTING.md](CONTRIBUTING.md) and
[docs/architecture.md](docs/architecture.md), and follow the
[Code of Conduct](CODE_OF_CONDUCT.md). [GOVERNANCE.md](GOVERNANCE.md) says
how umbra is run and who decides. [ROADMAP.md](ROADMAP.md) says where it is
going. [docs/security.md](docs/security.md) says what you can and cannot
expect of umbra's security. Report security vulnerabilities as
[SECURITY.md](SECURITY.md) describes. [CHANGELOG.md](CHANGELOG.md) lists the
notable changes.

## License

Copyright The Umbra Authors. Licensed under the
[Apache License, Version 2.0](LICENSE). See [NOTICE](NOTICE) and
[AUTHORS](AUTHORS).
