# Third-party versions

Every git submodule under `third_party/`, pinned to an official release tag.
CI checks that each row matches the submodule commit recorded in the
repository and that each license is on the allow-list. Update the row in the
same commit that moves a submodule.

The downloads below that the Dockerfiles pin by version and SHA-256 (the
build-time downloads, the NVIDIA stack and the toolchain image's own tools:
git-cliff, git-flow-next, actionlint, ShellCheck, scc and ctcache) are
watched, not bumped: the `submodules` workflow's weekly
`python3 -m forge deps --check-downloads` compares each Dockerfile `ARG` with
the newest stable release upstream and reports those behind in one issue
labelled `dependencies`. Each is bumped by hand, its version and SHA-256 in
the Dockerfile in the same commit as its row here; CUDA and OptiX only by a
deliberate decision, since each raises the minimum NVIDIA driver of the GPU
hosts. The Ubuntu packages follow the image's Ubuntu release.

Columns: `Path` is the submodule path, `Tag` the upstream release tag,
`Commit` the full commit the tag points to, and `License` an SPDX license
expression.

`LicenseRef-TOST-1.0` is the Tomorrow Open Source Technology License 1.0 of
Pixar's projects, which has no SPDX identifier: the Apache License 2.0 with a
different section 6 (Trademarks). `LicenseRef-Ptex` is the license of Disney's
Ptex, which has no SPDX identifier: the BSD 3-Clause License with a
disclaimer that also disclaims the warranties of non-infringement and title.
`LicenseRef-FuzzTest` is the license of Google's FuzzTest, which has no
SPDX identifier: the Apache License 2.0 for the whole, the BSD 3-Clause
License for its generated ANTLR parser, which umbra does not build, and,
for the two files of its UTF-8 decoder (`fuzztest/internal/domains/rune.*`),
a notice of Lucent Technologies that permits any use, copy, modification
and distribution with the notice kept, without warranty.

| Name | Path | Tag | Commit | License |
|---|---|---|---|---|
| LLVM | `third_party/llvm-project` | `llvmorg-23.1.8` | `8bd1f7f0e77138b8a5a310dd1d74e74510aa32a3` | `Apache-2.0 WITH LLVM-exception` |
| GoogleTest | `third_party/googletest` | `v1.18.0` | `063de7e9578f82b369302001269680b4b1553359` | `BSD-3-Clause` |
| Google Benchmark | `third_party/benchmark` | `v1.10.0` | `a6b4a9f00b36c19af9997d68a1cf6e0b5b3d032c` | `Apache-2.0` |
| oneTBB | `third_party/oneTBB` | `v2023.2.0` | `41158a44ab3fb7ac5df7f99ef82626c87607447f` | `Apache-2.0` |
| Embree | `third_party/embree` | `v4.5.0` | `3b7e4ee746ce8ed25b206fb2f4d2709e9f8109ce` | `Apache-2.0` |
| OpenQMC | `third_party/openqmc` | `v0.7.1` | `72617f52751d53a4ca49f60fd0cb4f5946236f2f` | `Apache-2.0` |
| Imath | `third_party/Imath` | `v3.2.3` | `5f27ba266d3ea1565e912570c30b5eafc89959f1` | `BSD-3-Clause` |
| OpenEXR | `third_party/openexr` | `v3.5.5` | `486e238dd28ba6fed22528005b05f9f15bef0cc0` | `BSD-3-Clause` |
| OpenSubdiv | `third_party/OpenSubdiv` | `v3_8_0` | `1d90921ea32b9dcae31d30b907cbacefc0c616bf` | `LicenseRef-TOST-1.0` |
| MaterialX | `third_party/MaterialX` | `v1.39.6` | `670d0928feb760bdc7c52f86690aa0837afe35cd` | `Apache-2.0` |
| yaml-cpp | `third_party/yaml-cpp` | `yaml-cpp-0.9.0` | `56e3bb550c91fd7005566f19c079cb7a503223cf` | `MIT` |
| pystring | `third_party/pystring` | `v1.2.0` | `1922c8f2b48e3beb6831c27b4811b58995e986cf` | `BSD-3-Clause` |
| OpenColorIO | `third_party/OpenColorIO` | `v2.6.0` | `10a43ec1df03d072ca9a9e2fb3f26e454b0900d8` | `BSD-3-Clause` |
| {fmt} | `third_party/fmt` | `12.2.1` | `208219daff58f2a7438f6931cc2ddc358acf33ef` | `MIT` |
| robin-map | `third_party/robin-map` | `v1.4.1` | `bd14e6830a1474fed9d2d03f5c3b0683d818d540` | `MIT` |
| nlohmann/json | `third_party/json` | `v3.12.0` | `55f93686c01528224f448c19128836e7df245f72` | `MIT` |
| mjansson/mdns | `third_party/mdns` | `1.4.3` | `1727be0602941a714cb6048a737f0584b1cebf3c` | `Unlicense` |
| Abseil | `third_party/abseil-cpp` | `20260817.0` | `2065f4ded0558c6f89fee67c8e5228feb4eb960e` | `Apache-2.0` |
| RE2 | `third_party/re2` | `2025-11-05` | `927f5d53caf8111721e734cf24724686bb745f55` | `BSD-3-Clause` |
| libtiff | `third_party/libtiff` | `v4.7.2` | `d01a94be176f5f6a87f7ee1c0b32e65416aa2b4d` | `libtiff` |
| pugixml | `third_party/pugixml` | `v1.16` | `c8033ce9d039e7f9d134877c363397b3cfe20816` | `MIT` |
| Ptex | `third_party/ptex` | `v2.5.4` | `42787491dbea182e339074d305b782b14f1ca2be` | `LicenseRef-Ptex` |
| OpenImageIO | `third_party/OpenImageIO` | `v3.2.2.0` | `96377f681cc9e6650c8534671f4fc36b3c8acbc1` | `Apache-2.0` |
| OpenVDB | `third_party/openvdb` | `v14.0.0` | `ecae2bda85744412b0cd47e1b8e1e4e76beb7b88` | `Apache-2.0` |
| OSL | `third_party/OpenShadingLanguage` | `v1.15.8.0` | `b64c29cc2540c398265942edc44650aea3a8c103` | `BSD-3-Clause` |
| Alembic | `third_party/alembic` | `1.8.13` | `2bcc4e59d5ca66c41badad7713786c79dc030d4e` | `BSD-3-Clause` |
| OpenUSD | `third_party/OpenUSD` | `v26.11.1` | `96c1989167d2aaab5bd34627f32a321a6b79866b` | `LicenseRef-TOST-1.0` |
| Open Image Denoise | `third_party/oidn` | `v2.5.1` | `6602ee2ca38a1a2a02135beed8f6e68eed630180` | `Apache-2.0` |
| Open PGL | `third_party/openpgl` | `v0.7.1` | `5c50cd7a331647a69e28cc8a19ff204039cbe78d` | `Apache-2.0` |
| libaom | `third_party/libaom` | `v3.15.3` | `b141d9c45db236335351c8a4b2a14b3ade27c937` | `BSD-2-Clause` |
| FFmpeg | `third_party/FFmpeg` | `n9.1` | `74e4393595cf2b5857f0da925c4e0dd74ea306e5` | `LGPL-2.1-or-later` |
| libsodium | `third_party/libsodium` | `1.0.22-RELEASE` | `77e1ce5d6dee871c49ef211222ba18ef0c486bda` | `ISC` |
| FuzzTest | `third_party/fuzztest` | `2026-06-29` | `704efb341c23011cab2a750efcdd16ad04882c80` | `LicenseRef-FuzzTest` |

FuzzTest and RE2, which only FuzzTest links, are test-only dependencies:
only umbra's tests link them, for their property tests, and nothing that
umbra installs or a release carries does.

libaom carries, besides its license, the Alliance for Open Media Patent
License 1.0 (`PATENTS`), which the install ships with it. FFmpeg is the one
copyleft submodule, allowed for its path only
(`docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md`): it is built
LGPL, as shared libraries, and the install ships its corresponding source.

Open Image Denoise has nested submodules of its own, pinned by its commit:
`weights`, the trained weights of its filters, whose files are in Git LFS
(`Apache-2.0`), and `external/cutlass`, NVIDIA's CUTLASS, which its CUDA
device compiles in (`BSD-3-Clause`). `forge deps --checkout-submodules`
checks out these two and pulls the weights; it leaves out
`external/composable_kernel`, which only the HIP device uses.

## Ubuntu packages

The C dependencies of the submodules are not submodules: they are Ubuntu
packages of the image's release, installed by `docker/deps.Dockerfile`, the
`-dev` package in the stage that builds the submodules and the runtime package
in the image. zlib and zstd keep their `-dev` packages in the image too: umbra
finds OpenVDB through `FindOpenVDB.cmake`, which finds them. Their C++ dependencies are submodules, built against libc++,
because Ubuntu builds its C++ libraries against libstdc++. So is libtiff, a
C library: Ubuntu's `libtiff6` links the C++ `liblerc4`.

The release image, built by `docker/umbra.Dockerfile`, takes the runtime
packages that umbra loads, and those they depend on, as Chisel slices cut
from the same release: those of `canonical/chisel-releases`, at the commit
the Dockerfile pins, and, for a package it does not slice yet, ours in
`docker/chisel/slices/`.

| Name | Needed by | Packages | License |
|---|---|---|---|
| hwloc | oneTBB (`libtbbbind_2_5`, NUMA-aware task arenas) | `libhwloc-dev`, `libhwloc15` | `BSD-3-Clause` |
| libdeflate | OpenEXR (ZIP compression), Ptex (compression) | `libdeflate-dev`, `libdeflate0` | `MIT` |
| zstd | OpenEXR, OpenVDB (ZSTD compression) | `libzstd-dev`, `libzstd1` | `BSD-3-Clause OR GPL-2.0-only` |
| expat | OpenColorIO (CLF and CTF transform files) | `libexpat1-dev`, `libexpat1` | `MIT` |
| zlib | OpenColorIO, through minizip-ng; OpenVDB and NanoVDB (ZIP compression) | `zlib1g-dev`, `zlib1g` | `Zlib` |
| minizip-ng | OpenColorIO (`.ocioz` config archives) | `libminizip-ng-dev`, `libminizip-ng4t64` | `Zlib` |
| libjpeg-turbo | OpenImageIO (JPEG), libtiff (JPEG compression) | `libjpeg-turbo8-dev`, `libjpeg-turbo8` | `IJG AND BSD-3-Clause AND Zlib` |
| libpng | OpenImageIO (PNG), FreeType | `libpng-dev`, `libpng16-16t64` | `libpng-2.0` |
| libwebp | OpenImageIO (WebP), libtiff (WebP compression) | `libwebp-dev`, `libwebp7`, `libwebpdemux2`, `libwebpmux3` | `BSD-3-Clause` |
| giflib | OpenImageIO (GIF) | `libgif-dev`, `libgif7` | `MIT` |
| OpenJPEG | OpenImageIO (JPEG 2000) | `libopenjp2-7-dev`, `libopenjp2-7` | `BSD-2-Clause` |
| FreeType | OpenImageIO (text rendering) | `libfreetype-dev`, `libfreetype6` | `FTL OR GPL-2.0-or-later` |
| flex | OSL (the lexers of oslc and the .oso reader), build only | `flex` | `BSD-3-Clause` |
| GNU Bison | OSL (their parsers), build only | `bison` | `GPL-3.0-or-later WITH Bison-exception-2.2` |
| GNU Make | FFmpeg (its build), build only | `make` | `GPL-3.0-or-later` |
| NASM | libaom and FFmpeg (their SIMD assembly), build only | `nasm` | `BSD-2-Clause` |
| xauth | xclip (the X11 display's cookie), image only | `xauth` | `MIT` |
| xclip | the terminal's clipboard, image only | `xclip` | `GPL-2.0-or-later` |

### Build tools of the toolchain image

`docker/toolchain.Dockerfile` installs these Ubuntu packages, of the image's
Ubuntu release, for every build made on the image. No release image carries
them.

| Name | Needed by | Packages | License |
|---|---|---|---|
| pkgconf | FFmpeg (finding libaom); umbra's FFmpeg and libsodium bridges, build only | `pkgconf` | `ISC` |

## Python packages of penumbra

The packages that penumbra, the render farm manager, runs on. They are in the
penumbra image alone, not in umbra's. `apps/penumbra/requirements.txt` pins
the version and the hash of each. The image's SBOM takes the license of each
from here.

Two packages are under the LGPL 3, for penumbra alone
(docs/adr/0083-the-engine-runs-on-sqlite-postgresql-and-mariadb.md).
`psycopg-binary` also contains libraries of others, whose license texts the
image holds in `/opt/penumbra/share/licenses/psycopg-binary/`. libpq, OpenSSL,
MIT Kerberos, OpenLDAP, Cyrus SASL and libcom_err have permissive licenses.
keyutils and libcrypt are under `LGPL-2.1-or-later`.

| Name | Needed by | License |
|---|---|---|
| alembic | the update of the database's tables | `MIT` |
| annotated-doc | FastAPI | `MIT` |
| annotated-types | Pydantic | `MIT` |
| anyio | httpx, Starlette | `MIT` |
| certifi | httpx (the certificates of the public authorities) | `MPL-2.0` |
| click | uvicorn | `BSD-3-Clause` |
| fastapi | the engine's API | `MIT` |
| h11 | httpcore, uvicorn | `MIT` |
| httpcore | httpx | `BSD-3-Clause` |
| httpx | the calls of the engine and of podman | `BSD-3-Clause` |
| idna | anyio, httpx | `BSD-3-Clause` |
| mako | Alembic | `MIT` |
| markupsafe | Mako | `BSD-3-Clause` |
| opentelemetry-api | FastAPI | `Apache-2.0` |
| psycopg | the driver of PostgreSQL | `LGPL-3.0-only` |
| psycopg-binary | psycopg (its compiled part, and libpq) | `LGPL-3.0-only` |
| pydantic | the models of the API, the configuration | `MIT` |
| pydantic-core | Pydantic | `MIT` |
| pymysql | the driver of MariaDB | `MIT` |
| sqlalchemy | the engine's database | `MIT` |
| starlette | FastAPI | `BSD-3-Clause` |
| typing-extensions | Pydantic, SQLAlchemy | `PSF-2.0` |
| typing-inspection | Pydantic | `MIT` |
| uvicorn | the engine's web server | `BSD-3-Clause` |

## Open-source build-time downloads

Prebuilt tools that build a submodule and stay out of what umbra ships,
downloaded by the `ispc` stage of `docker/toolchain.Dockerfile`, which pins
the archive of each architecture, amd64 and arm64, by version and SHA-256.

| Name | Version | Source | License |
|---|---|---|---|
| ISPC | 1.32.0 | `ispc/ispc` release archive | `BSD-3-Clause` |

## Proprietary build-time downloads

Not submodules, and so not on the license allow-list: the NVIDIA development
stack of the GPU module, downloaded by the `nvidia` stage of
`docker/toolchain.Dockerfile`, which pins each archive by version and SHA-256.
They are taken for both architectures, the `linux-x86_64` archives on amd64
and the `linux-sbsa` ones on arm64, one version with a SHA-256 for each.
They are not redistributable, which is why the `umbra-toolchain` image, and
the `umbra-deps` image built on it, are private packages. Only the CUDA runtime ends up in what umbra ships: `libcudart_static.a`,
linked into `libumbra-gpu.so` and into OpenSubdiv's osdGPU, is redistributable
inside an application under the CUDA EULA (Attachment A). The shared
`libcudart.so` is never used: it needs libstdc++ and libgcc_s. The OptiX
Toolkit's ShaderUtil is open source, under the BSD 3-Clause License. Its
headers are compiled into `libumbra-gpu.so`, so the install of umbra ships its
license text, in `share/licenses/optix-toolkit/`.

| Name | Version | Source | License |
|---|---|---|---|
| CUDA Toolkit components (nvcc, crt, libnvvm) | 13.5.79 (CUDA 13.5.1) | NVIDIA CUDA redist archives | CUDA Toolkit EULA |
| CUDA Toolkit components (cudart) | 13.5.76 (CUDA 13.5.1) | NVIDIA CUDA redist archives | CUDA Toolkit EULA |
| CUDA developer tools (cuobjdump, nvdisasm) | 13.5.76 (CUDA 13.5.1) | NVIDIA CUDA redist archives | CUDA Toolkit EULA |
| CUDA developer tools (compute-sanitizer, cuda-gdb) | 13.5.76 (CUDA 13.5.1) | NVIDIA CUDA redist archives | CUDA Toolkit EULA (cuda-gdb: GPL-3.0-or-later, with its source in `/opt/cuda/extras/`) |
| CCCL | 13.3.5.0.6 | NVIDIA CUDA redist archives | CCCL EULA |
| cuRAND headers (no libraries) | 10.4.5.76 (CUDA 13.5.1) | NVIDIA CUDA redist archives | CUDA Toolkit EULA |
| OptiX headers | 9.1.0 | `NVIDIA/optix-dev` release archive | NVIDIA DesignWorks SDK license (BSD-3-Clause for some headers) |
| OptiX Toolkit (ShaderUtil headers) | 1.3.0 | `NVIDIA/optix-toolkit` release archive | `BSD-3-Clause` |
