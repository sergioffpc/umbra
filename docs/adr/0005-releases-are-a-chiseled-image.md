# Releases are a chiseled OCI image

This decision is revised by docs/adr/0029-linux-arm64-is-a-native-target.md,
under which the image is a manifest list of `linux/amd64` and `linux/arm64`.
It is revised by
docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md, under which
a release also carries the `penumbra` image, tagged as umbra's is, and the
wheel of penumbra's command line among the GitHub Release's assets.

A release of umbra is one container image, `ghcr.io/sergioffpc/umbra`, and
nothing else to run: its tag's GitHub Release carries the notes and the
files that describe and sign that image, no binary. umbra loads about fifty
shared libraries: its own toolchain's (libc++, libunwind, LLVM), the C++
dependencies built from `third_party/`, and C libraries from Ubuntu. An image ships them together, in versions that
were tested together, where an archive would have to match the glibc and
the libraries of each system it lands on.

```
docker run --rm --gpus all -v "$PWD:/work" ghcr.io/sergioffpc/umbra:0.2.0 \
    render --devices=gpu0 ...
```

The image is chiseled: its Ubuntu libraries are cut with Canonical's Chisel
from the packages of the Ubuntu release the build uses, slice by slice, so
it holds the files umbra loads and their copyright notices, with no shell,
no package manager and no other tools. The Chisel slices come from
`canonical/chisel-releases`. A package that has no slice there gets one of
our own, in `docker/chisel/slices/`. The build stops when upstream slices a
package of ours, and ours is then deleted.

Of the libraries umbra builds, the image takes those that `umbra`, the GPU
module and OpenUSD's plugins need, collected from their dynamic sections when
umbra is installed. The GPU module and the plugins themselves are loaded with
`dlopen`, which the dynamic sections do not show: the plugins are those the
`plugInfo.json` files of OpenUSD name. CI checks that the image starts:
`umbra version`, `umbra devices` and `umbra render`, all of which initialize
every library. CI has no GPU, so the GPU module's use of the driver's CUDA
and OptiX, which the NVIDIA Container Toolkit mounts into the container, is
not verified in the image.

The image's contract:

- `/opt/umbra/bin/umbra`, `/opt/umbra/lib/` with the GPU module, the
  libraries and `usd/`, the resources through which OpenUSD loads its own
  libraries as plugins, and `/opt/umbra/plugin/usd/`, its other plugins.
  Binaries find their libraries through `RUNPATH=$ORIGIN/../lib`, without
  `LD_LIBRARY_PATH`.
- `ENTRYPOINT ["/opt/umbra/bin/umbra"]` and `CMD ["--help"]`.
- An unprivileged user, UID and GID 65532, and `WORKDIR /work`, where scenes
  and outputs are mounted.
- The license texts of umbra and of everything in the image in
  `/opt/umbra/share/licenses/<component>/`.

The image is `linux/amd64` only, built for `x86-64-v3` (AVX2, FMA, BMI2), as
every build is. umbra checks the CPU before anything else and stops with a
fatal error on one without it, rather than with an illegal instruction.

A signed `vX.Y.Z` tag on `main` builds and publishes the image, tagged
`X.Y.Z`, `X.Y`, `X` and `latest`. Release and hotfix pull requests build and
check it without publishing, so that a missing slice or library shows up
before the tag. The published image is signed with cosign, keyless, under
the identity of the workflow, and carries a SLSA build provenance
attestation and an SPDX SBOM, which lists the Ubuntu packages, the
submodules and their licenses.

The same workflow then creates the GitHub Release of the tag, titled
`umbra X.Y.Z`, whose notes are the version's section of `CHANGELOG.md` and
whose assets are, for the image's digest:

- `umbra-X.Y.Z.intoto.jsonl`, the Sigstore bundle of its SLSA build
  provenance attestation;
- `umbra-X.Y.Z.sigstore.json`, the Sigstore bundle of its cosign signature;
- `umbra-X.Y.Z.spdx.json`, its SPDX SBOM.

Only the job that creates the Release may write the repository's contents.
Release and hotfix pull requests write the SBOM and the notes without
publishing them; the provenance and the signature are made only by the tag,
since each is an entry of Sigstore's public transparency log.

## Consequences

- CMake gains `install()` rules that lay out `bin/`, `lib/`, `plugin/` and
  `share/licenses/` with the relative RUNPATH; the image copies that tree.
- A dependency that adds a library from Ubuntu needs its slice; one whose
  libraries umbra installs needs its entry in the table of components of
  `cmake/InstallRuntime.cmake`, which finds its license texts. A library
  that umbra loads with `dlopen` and OpenUSD does not name must be added to
  the install rules.
- Users without containers have no release to install, since the GitHub
  Release carries no binary; an archive of the same tree can be added if
  someone needs it.
