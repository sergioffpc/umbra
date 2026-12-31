# core

The `core` module holds what every file of umbra is written with:

- how a function says that it failed;
- the marks and the checks that catch mistakes in the code;
- the marks of code that is written once, and compiled for CPUs and GPUs;
- which umbra this is: its version, and the commit it was built from.

Each header explains its idea in full. This page says where to find what.

The module depends on no other module of umbra. Every module depends on it.

Public headers (`include/umbra/base/core/`):

- Identity of the binary:
  - `version.h`: the umbra version, from the CMake project.
  - `build.h`: `Build`, one version of umbra built from one commit. A
    version and a commit travel together as a `Build`. `ThisBuild` is the
    binary's own, whose commit ends with `-dirty` when the source tree has
    uncommitted changes. `Abbreviated` cuts the commit as a checkpoint and
    a report record it.
  - `build_info.h`: the build type, the target architecture and the
    compiler. Every build generates it, with `ThisBuild`.
- Errors and handles:
  - `error.h`: `Error`, the error type, marked `[[nodiscard]]`. Functions
    return it as `std::expected<T, Error>`.
  - `lazy_format.h`: a format string and its arguments, formatted only
    when asked. The CUDA and OptiX bridges take the message of a call's
    error this way, so a call that succeeds formats nothing. The file is
    header-only, since those bridges are linked into the GPU module. The
    GPU module links no umbra module.
  - `handle_owner.h`: the owner of a library's handle. It releases the
    handle with the library's own function. It is header-only for the same
    bridges.
- Compilation and contracts:
  - `single_source.h`: `UMBRA_HOST_DEVICE` marks the functions written
    once for the CPU and the GPU. clang compiles them for the CPU devices,
    and nvcc for the GPU devices. `UMBRA_NONBLOCKING` declares the
    functions of the hot path `[[clang::nonblocking]]` under clang, and
    is empty under nvcc. `UMBRA_CONSTANT_TABLE` declares a constant table
    that single-source code indexes as it runs: `inline` under clang, and
    `static __device__` under nvcc, in the GPU's global memory. The header
    is in `core` so that every module can mark its functions, `math` and
    the render backend among them.
  - `safety.h`: the `UMBRA_` annotation macros, for lifetimes,
    nullability, thread safety and unsafe buffer regions. It also holds
    the assertions of the invariants no type expresses
    (`docs/adr/0059-invariants-no-type-expresses-are-asserted.md`). Each
    assertion aborts with its message:
    - `UMBRA_ASSERT`, `UMBRA_DEBUG_ASSERT` and `UMBRA_UNREACHABLE`;
    - `UMBRA_EXPECTS` and `UMBRA_ENSURES`, the contracts of the rendering
      code.

The tests are in `tests/base/core/`.
