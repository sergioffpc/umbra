# Prebuilt tools of the deps image

Revised by docs/adr/0029-linux-arm64-is-a-native-target.md. Each tool is
taken for the image's architecture, amd64 or arm64, and pinned per
architecture.

Revised by docs/adr/0082-viewers-run-on-the-host.md. tev left the deps
image, with its window libraries and Mesa: viewers run on the host. The
rule below stays for a tool a developer runs in the image.

The deps image is the development environment. tev is its best HDR viewer
for comparing renders. tev follows none of the image's rules for what it
builds:

- It is GPL-3.0-only from version 2, off the submodules' permissive
  allow-list.
- It is not in Ubuntu.
- Its Linux release is an AppImage built with GCC. So it needs libstdc++
  and libgcc_s, which nothing else under `/opt/umbra` may need.

Building tev from source against libc++ means building and patching the two
dozen libraries it vendors. This decision takes such a tool prebuilt
instead, and keeps it apart from everything umbra uses.

## The rule

The deps image may carry a tool as its upstream release binary, outside the
submodules and the dependency build, when all of these hold:

- it is a program that a developer runs in the deps image, and umbra
  neither links it nor loads it nor runs it;
- `docker/deps.Dockerfile` downloads it from the upstream release, pinned by
  version and SHA-256, into `/opt/<tool>`, never under `/opt/umbra`;
- it is never part of a release image, which carries only umbra and what
  umbra loads (see `0005-releases-are-a-chiseled-image.md`).

Such a tool may then have a copyleft license and may need a GCC runtime.
`third_party/versions.md` lists it under **Prebuilt tools** with its version,
source and license. It lists the tool's system libraries in the Ubuntu
packages table.
The toolchain image already carries one tool of this kind: cuda-gdb,
GPL-3.0-or-later.

## Why it is safe

umbra's license stays Apache-2.0 because no copyleft code reaches a program
built from umbra. The tool is a separate program, and only the developer
runs it. The release image is assembled from what umbra loads, so a tool
cannot reach it. A library there that the table of components does not
cover stops the install.

umbra stays free of the GCC runtime too. The tool lives outside
`/opt/umbra`, which `forge audit --no-gcc-runtime` checks in the deps image.
umbra, its build trees and the dependency build never link anything from the
tool's directory. libstdc++ and libgcc_s are in the image anyway, because
Ubuntu's own packages need them. The rule keeps them out of what umbra
builds, not out of the image.

## Consequences

- Choosing a tool no longer depends on its license or its C++ runtime, only
  on where it runs.
- The image does not rebuild the tool. A new version is a new pinned
  version and SHA-256 in `docker/deps.Dockerfile`. That changes the deps
  image's tag. `forge deps --bump-submodules` does not see it.
- The tool's source is the upstream tag its release was built from.
  `third_party/versions.md` names that tag. The image does not carry the
  source.
- A library is still never taken this way. The dependency build builds what
  umbra links from a submodule with a permissive license.
