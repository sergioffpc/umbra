# Releases are a chiseled OCI image

This decision is revised by three ADRs:

- docs/adr/0029-linux-arm64-is-a-native-target.md makes the image a
  manifest list of `linux/amd64` and `linux/arm64`.
- docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md adds to a
  release the `penumbra` image, tagged as umbra's is. It also adds the
  wheel of penumbra's command line to the GitHub Release's assets.
- docs/adr/0079-the-agent-drives-podman-through-its-rest-api.md chisels the
  `penumbra` image too, from the same Ubuntu release and slices. Its one
  program is Python.

A release of umbra is one container image, `ghcr.io/sergioffpc/umbra`, and
nothing else to run. Its tag's GitHub Release carries the notes and the
files that describe and sign that image, and no binary.

umbra loads about fifty shared libraries:

- its own toolchain's (libc++, libunwind, LLVM);
- the C++ dependencies built from `third_party/`;
- C libraries from Ubuntu.

An image ships them together, in versions that were tested together. An
archive would have to match the glibc and the libraries of each system it
lands on.

```
docker run --rm --gpus all -v "$PWD:/work" ghcr.io/sergioffpc/umbra:0.2.0 \
    render --devices=gpu0 ...
```

The image is chiseled. Canonical's Chisel cuts its Ubuntu libraries, slice by
slice, from the packages of the Ubuntu release the build uses. The image
then holds the files umbra loads and their copyright notices. It has no
shell, no package manager and no other tools. The Chisel slices come from
`canonical/chisel-releases`. A package that has no slice there gets one of
our own, in `docker/chisel/slices/`. The build stops when upstream slices a
package of ours, and ours is then deleted.

Of the libraries umbra builds, the image takes those that three things need:
`umbra`, the GPU module and OpenUSD's plugins. Installing umbra collects
them from the dynamic sections of those three. umbra loads the GPU module
and the plugins themselves with `dlopen`, which the dynamic sections do not
show. The plugins are those that OpenUSD's `plugInfo.json` files name.

CI checks that the image starts, with `umbra version`, `umbra devices` and
`umbra render`. All three initialize every library. CI has no GPU. The GPU
module uses the driver's CUDA and OptiX, which the NVIDIA Container Toolkit
mounts into the container. That use is therefore not verified in the
image.

The image's contract:

- `/opt/umbra/bin/umbra`, `/opt/umbra/lib/` and `/opt/umbra/plugin/usd/`:
  - `/opt/umbra/lib/` holds the GPU module, the libraries and `usd/`. The
    `usd/` directory holds the resources through which OpenUSD loads its
    own libraries as plugins.
  - `/opt/umbra/plugin/usd/` holds the other plugins OpenUSD loads.
  - Binaries find their libraries through `RUNPATH=$ORIGIN/../lib`, without
    `LD_LIBRARY_PATH`.
- `ENTRYPOINT ["/opt/umbra/bin/umbra"]` and `CMD ["--help"]`.
- An unprivileged user, UID and GID 65532, and `WORKDIR /work`, where scenes
  and outputs are mounted.
- The license texts of umbra and of everything in the image in
  `/opt/umbra/share/licenses/<component>/`.

The image is `linux/amd64` only. It is built for `x86-64-v3` (AVX2, FMA,
BMI2), as every build is. umbra checks the CPU before anything else. On a
CPU without `x86-64-v3`, umbra stops with a fatal error rather than with an
illegal instruction.

A signed `vX.Y.Z` tag on `main` builds and publishes the image. The image is
tagged `X.Y.Z`, `X.Y`, `X` and `latest`. Release and hotfix pull requests
build and check the image without publishing it. A missing slice or library
then shows up before the tag. The published image is signed with cosign,
keyless, under the identity of the workflow. It carries a SLSA build
provenance attestation and an SPDX SBOM. The SBOM lists the Ubuntu
packages, the submodules and their licenses.

The same workflow then creates the GitHub Release of the tag, titled
`umbra X.Y.Z`. Its notes are the version's section of `CHANGELOG.md`. Its
assets are, for the image's digest:

- `umbra-X.Y.Z.intoto.jsonl`, the Sigstore bundle of its SLSA build
  provenance attestation;
- `umbra-X.Y.Z.sigstore.json`, the Sigstore bundle of its cosign signature;
- `umbra-X.Y.Z.spdx.json`, its SPDX SBOM.

Only the job that creates the Release may write the repository's contents.
Release and hotfix pull requests write the SBOM and the notes without
publishing them. Only the tag makes the provenance and the signature, since
each is an entry of Sigstore's public transparency log.

## Consequences

- CMake gains `install()` rules that lay out `bin/`, `lib/`, `plugin/` and
  `share/licenses/` with the relative RUNPATH. The image copies that tree.
- A dependency that adds a library from Ubuntu needs its slice.
- A dependency whose libraries umbra installs needs its entry in the table
  of components of `cmake/InstallRuntime.cmake`. That table finds its
  license texts.
- A library that umbra loads with `dlopen`, and that OpenUSD does not name,
  must be added to the install rules.
- Users without containers have no release to install, since the GitHub
  Release carries no binary. An archive of the same tree can be added if
  someone needs it.
