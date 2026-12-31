# Umbra

[![CI](https://github.com/sergioffpc/umbra/actions/workflows/ci.yml/badge.svg?branch=develop)](https://github.com/sergioffpc/umbra/actions/workflows/ci.yml?query=branch%3Adevelop)
[![OpenSSF Scorecard](https://api.scorecard.dev/projects/github.com/sergioffpc/umbra/badge)](https://scorecard.dev/viewer/?uri=github.com/sergioffpc/umbra)
[![OpenSSF Best Practices](https://www.bestpractices.dev/projects/17332/badge)](https://www.bestpractices.dev/projects/17332)
[![Release](https://img.shields.io/github/v/tag/sergioffpc/umbra?sort=semver&label=release)](https://github.com/sergioffpc/umbra/pkgs/container/umbra)
[![License](https://img.shields.io/github/license/sergioffpc/umbra)](LICENSE)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C?logo=cplusplus)](https://en.cppreference.com/w/cpp/23)
[![Conventional Commits](https://img.shields.io/badge/Conventional%20Commits-1.0.0-FE5196?logo=conventionalcommits&logoColor=white)](https://www.conventionalcommits.org/en/v1.0.0/)
[![Written with Claude](https://img.shields.io/badge/written%20with-Claude-D97757?logo=claude&logoColor=white)](#about-this-project)

Umbra makes images from the description of a 3D scene. A scene holds the
objects, the materials they are made of, the lights and a camera. Umbra
computes the light that reaches the camera, and writes it as an image. You run
it from the command line.

![A scene rendered by umbra's latest release](docs/images/showcase.png)

This image shows what the latest release renders. Each release renders
[examples/showcase.usda](examples/showcase.usda) again, and the scene grows
with what the release adds. The image is the denoised color, explained below.
A file such as this one cannot hold light as bright as umbra computes it. So
the ACES 2.0 view for ordinary screens (SDR, sRGB) maps the light to what it
can hold.

How umbra works, in short:

- **It follows paths of light.** For each pixel, umbra follows many random
  paths between the camera and the lights, as they bounce from surface to
  surface. The pixel is the mean of what they bring. This method is called
  path tracing. It is **physically based**: it computes with the laws that
  real light follows.
- **It reads USD.** OpenUSD, or USD for short, is a format in which programs
  exchange 3D scenes. The scene file also says which images to make, in its
  render settings.
- **It writes OpenEXR files**, an image format that holds very bright values
  and several images at once. Umbra can write four for each pixel:
  - the color, which is the light that reaches the camera;
  - the albedo, which is the surface's own color, without the lighting;
  - the normal, which is the direction the surface faces;
  - the depth, which is the distance to the surface.
- **It takes the noise out of the frames on disk.** `umbra denoise` adds the
  denoised color to each frame's file, without the grain that random paths
  leave. It reads the color, the albedo and the normal of the frame.
- **It renders on all the processors of the machine**, or on all its NVIDIA
  GPUs, or on those you choose. Several machines can render one image together.
- **It shows the image as it renders**, in
  [tev](https://github.com/Tom94/tev), an image viewer. The image starts with
  grain and clears up.
- **Its lights behave as real lights do**: every light lights everything. USD
  has controls that no real lamp has, such as one that keeps a light from
  lighting an object. Umbra ignores them, and warns of each one.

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
a ray tracer. It is also a way to teach and to learn how a ray tracer works,
and which algorithms are the most recent. Umbra does not compete with ray
tracers written by hand. The aim is to understand how a ray tracer good enough
for production works, applying my own ideas, without spending years developing
it.

## Status

Umbra renders whole scenes, and does not yet render every kind of light and
material. This is what it does:

- **Light goes from a light to the camera by way of any number of surfaces.**
  So the floor lights a ceiling that no lamp reaches. A path ends where it
  meets a light. It may also end at random, once it carries little light.
- **Six kinds of light light the scene**: sphere, rect (a rectangle), disk,
  cylinder, distant (far away, as the sun) and dome (all around, as the sky).
  A sphere light with `treatAsPoint` is a point light, and a cone makes it a
  spot. A dome has one color, and leaves out its texture. A mesh that glows
  lights nothing. Umbra warns of both.
- **Every surface is matte**: it sends light to all sides alike, as chalk
  does. It takes the base color of its material. That is the diffuse color of a
  UsdPreviewSurface, or the base color of a MaterialX standard, OpenPBR or glTF
  surface. A base color that comes from a texture, or from a value stored on
  the mesh such as `displayColor`, renders as a gray that sends back 18% of
  the light.
- **CPUs and NVIDIA GPUs render.** A run uses one of the two kinds, CPUs unless
  you ask for GPUs.

[Preparing a scene](apps/umbra/README.md#preparing-a-scene) in the manual has
the whole list.

**Until 1.0.0, any release may break compatibility**: a scene, a command or a
file that works with one release may not work with the next. A release that
does so has a new minor version, the second number, as from 0.5 to 0.6.

## Install

Each release of Umbra is a **container image**, a package that holds the
program and everything it needs. A **container** is the program running from
that package, apart from the rest of the machine. So you install a tool that
runs containers, and not umbra itself. The commands here use
[Podman](https://podman.io).

The image is `ghcr.io/sergioffpc/umbra`. The part after the `:` is its tag, and
says which release you get. For the release 0.6.1:

- `0.6.1` is that release;
- `0.6` is the latest release that starts with 0.6, and `0` the latest that
  starts with 0;
- `latest` is the latest of all.

Each tag stands for two images, one per kind of processor. `podman run`
downloads the one for your machine:

| Platform | CPUs | Renders on |
| --- | --- | --- |
| `linux/amd64` | x86-64 with AVX2, FMA and BMI2 (`x86-64-v3`) | CPUs and NVIDIA GPUs |
| `linux/arm64` | Armv8.2-A with FP16, DotProd and RCPC (`-march=armv8.2-a+fp16+dotprod+rcpc`): Apple M1 and later, Ampere Altra, AWS Graviton2 and later, NVIDIA Grace | CPUs and NVIDIA GPUs |

An older CPU lacks some of these features. The Cortex-A72 of the first AWS
Graviton and of the Raspberry Pi 4 is one. There, umbra stops with a fatal
error. On arm64, the error names what is missing.

To see what umbra can render on, and to render a scene, run these from the
directory of your scenes:

```sh
podman run --rm ghcr.io/sergioffpc/umbra:latest devices
podman run --rm -t --userns=keep-id:uid=65532,gid=65532 -v "$PWD:/work:z" \
  ghcr.io/sergioffpc/umbra:latest render scene.usda
```

Everything after the image's name goes to `umbra`. The options before it are
for Podman:

- `--rm` removes the container when umbra ends.
- `-t` gives the container a terminal. Umbra then redraws its progress line in
  place. Without a terminal, it prints a new line at every 10%.
- `-v "$PWD:/work:z"` shows the current directory inside the container as
  `/work`, where umbra runs. Umbra reads the scene there, and writes the images
  there. On a system with SELinux, `:z` changes the label of every file in the
  directory, so that the container may read it. So never run the command from
  your home directory.
- `--userns=keep-id:uid=65532,gid=65532` makes the images yours. Umbra runs in
  the container as the user 65532. When you run Podman without root, that user
  is another one than you, and may not write into your directory. The option
  makes the two the same user.

**With an NVIDIA GPU.** Install NVIDIA's driver and the
[NVIDIA Container Toolkit](https://docs.nvidia.com/datacenter/cloud-native/container-toolkit/latest/install-guide.html)
on the machine, amd64 or arm64. `--device nvidia.com/gpu=all` then gives the
container the GPUs and their driver. `--devices=all,gpu` has umbra render on
them, and not on the CPUs:

```sh
podman run --rm --device nvidia.com/gpu=all \
  ghcr.io/sergioffpc/umbra:latest devices
podman run --rm -t --device nvidia.com/gpu=all \
  --userns=keep-id:uid=65532,gid=65532 -v "$PWD:/work:z" \
  ghcr.io/sergioffpc/umbra:latest render scene.usda --devices=all,gpu
```

**With several NUMA nodes.** A NUMA node is a group of CPU cores with memory of
their own, which they reach faster than the memory of the others. A machine
with two processors often has two. Umbra makes a device of each node, and keeps
the memory of each device on its own node. A container may do that only with
`--cap-add SYS_NICE`. Without it, umbra warns once per device, and Linux
chooses where the memory goes.

To list the releases, run the command below. Podman shows at most 25 tags
unless `--limit` says otherwise:

```sh
podman search --list-tags --limit 100 ghcr.io/sergioffpc/umbra
```

The image holds the license texts of Umbra and of every component in it, in
`/opt/umbra/share/licenses/`. It holds the copyright file of each Ubuntu
package in `/usr/share/doc/<package>/`.

FFmpeg's libraries are `libavcodec`, `libavformat` and `libavutil`, in
`/opt/umbra/lib/`. They are under the LGPL 2.1 or later, so you may replace
them with your own build. Their source, with the script that configured it,
is in `/opt/umbra/share/source/FFmpeg.tar.gz`.

### On a Mac

Containers need Linux, so Podman runs a Linux virtual machine on the Mac. On
Apple M1 or later, it runs the arm64 image as it is, without translating it
with Rosetta. Give the virtual machine most of the Mac's cores and memory. Then
run umbra from the directory of your scenes:

```sh
podman machine init --cpus <cores> --memory <MiB>
podman machine start
podman run --rm ghcr.io/sergioffpc/umbra:latest devices
podman run --rm -t --userns=keep-id:uid=65532,gid=65532 -v "$PWD:/work" \
  ghcr.io/sergioffpc/umbra:latest render scene.usda
```

A Mac has no NVIDIA GPU, so `devices` lists the CPU device alone. To check that
Podman took the arm64 image:

```sh
podman image inspect --format '{{.Architecture}}' \
  ghcr.io/sergioffpc/umbra:latest    # arm64
```

### Verify the image

How do you know that the image you downloaded is the one that umbra's release
made, and that nobody changed it? Each release publishes three proofs:

- a **signature**: the image was signed by umbra's release workflow, the
  program on GitHub that builds each release. It is signed with
  [cosign](https://docs.sigstore.dev/cosign/), and no person holds a key;
- its **build provenance**: which source code, and which workflow, the image
  was built from, in the form that SLSA defines;
- its **SBOM**, a list of all the software in the image, in the form SPDX.

A tag names a **manifest list**, a short file that names the two images, one
per platform. The signature and the provenance cover the manifest list and each
image in it. Each image has an SBOM of its own.

To check the signature of the manifest list, with cosign:

```sh
cosign verify ghcr.io/sergioffpc/umbra:latest \
  --certificate-identity-regexp \
  '^https://github\.com/sergioffpc/umbra/\.github/workflows/release\.yml@refs/tags/v' \
  --certificate-oidc-issuer https://token.actions.githubusercontent.com
```

To check its build provenance, with the [GitHub CLI](https://cli.github.com/):

```sh
gh attestation verify oci://ghcr.io/sergioffpc/umbra:latest \
  --repo sergioffpc/umbra
```

To check the image of one platform, you need its **digest**, a number computed
from its content. The manifest list gives the digest of each:

```sh
podman manifest inspect ghcr.io/sergioffpc/umbra:latest
```

This prints a list, `manifests`. Each entry holds the `digest` of an image and
its `platform`, `linux/amd64` or `linux/arm64`. With that digest, check the
signature, the build provenance and the SBOM of the image:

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

The SBOM of an image lists three things:

- its Ubuntu packages, with their versions and architecture;
- Umbra;
- the third-party components built into it, with their versions and
  licenses.

The [GitHub Release](https://github.com/sergioffpc/umbra/releases) of each
version carries its release notes and the same proofs as files, which are
Sigstore bundles:

- for the manifest list, its build provenance (`umbra-X.Y.Z.intoto.jsonl`)
  and its signature (`umbra-X.Y.Z.sigstore.json`);
- for the image of each platform, `amd64` and `arm64`, its build provenance
  (`umbra-X.Y.Z-<arch>.intoto.jsonl`), its signature
  (`umbra-X.Y.Z-<arch>.sigstore.json`) and its SBOM
  (`umbra-X.Y.Z-<arch>.spdx.json`).

## Usage

`umbra help` lists the commands. `umbra help <command>` lists every option
of one command.

The repository holds a scene to try, the Cornell box: a small room with one
lamp. This command renders it into
`output/cornell_box/final/default/cornell_box.exr`:

```sh
umbra render examples/cornell_box.usda
```

Here `umbra` stands for the whole `podman run` command of [Install](#install),
up to the image's name.

The manual, [apps/umbra/README.md](apps/umbra/README.md), shows how to use
umbra, task by task. It first explains its words to a reader who is new to
rendering. Its [contents](apps/umbra/README.md#contents) list the tasks, from
rendering a scene to making a movie and rendering on several machines.
[examples/README.md](examples/README.md) describes the scenes of the
repository, and says where to find larger ones.

## penumbra, umbra's render farm

An animation is a long row of images, its frames, and each may take an hour or
more. penumbra shares the frames out among many machines, a render farm. It
splits the animation into tasks of a few consecutive frames, and queues them.
Each machine of the farm takes a task, renders it with umbra's image, and takes
the next.

penumbra is released with umbra, under the same version.
[Its manual](apps/penumbra/README.md) shows how to set up a farm and render on
it.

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
