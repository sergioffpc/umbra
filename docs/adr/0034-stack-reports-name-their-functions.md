# Stack reports name their functions

This decision revises docs/adr/0033-diagnostic-signals-are-handled-in-process.md
on how a frame of the thread stacks, and of the crash report, is named.

umbra is built with hidden symbols (`-fvisibility=hidden`). So `dladdr`,
the only lookup the reports had, found no name for umbra's own frames. The
reports wrote those frames as an object and an offset alone. Take a person
who sent SIGUSR1 to see where a render was stuck. They had to save the
report and run `llvm-symbolizer` from the very build that wrote it. A
worker, a container and the release image do not have that build.

Each frame is now written with two more things: the function it lies in,
demangled, and the offset of the frame in that function. They follow the
object and the offset in the object, which stay as they were:

```text
  #13 0x77261625f7d7 (/opt/umbra/lib/libumbra-gpu.so+0x25f7d7) umbra::ext::cuda::Synchronize()+0x27
```

## How a frame is named

- **The name comes from Abseil's symbolizer**, `absl::Symbolize`. The
  signal handler calls it as the report is written. The symbolizer reads
  the symbol table of the frame's object from its file. That table is
  `.symtab`, which the debug and the release builds both keep. When the
  object has no `.symtab`, as a stripped dependency, the table is
  `.dynsym`. Abseil's own demangler then demangles the name. The address
  looked up is the one the report already uses. That is the interrupted
  instruction, or the call: one byte before a return address.
- **The offset comes from the unwinder.** The start of the function is the
  start of its call frame information. LLVM's libunwind finds that for the
  address (`_Unwind_FindEnclosingFunction`). It matched the symbol's value
  in every frame checked against `llvm-nm`. Code without call frame
  information, as ISPC's kernels, is named without an offset.
- **When the symbolizer finds no name**, the frame falls back to `dladdr`'s
  exported symbol, as before, or to no name at all. A symbol is taken only
  when the address lies within its size. So a frame of a stripped library
  outside its exported functions stays unnamed. No name is better than a
  wrong one.
- **A name is never cut.** It is written from a buffer of 1 KiB. Abseil
  demangles into a buffer of its own of 1 KiB. Abseil leaves a name that
  does not fit there mangled. Abseil would cut a mangled name too long for
  the report's buffer, so the report leaves such a name out.
- **`PrepareStackTraces` calls `absl::InitializeSymbolizer`**, outside any
  handler, with the program's path. It also makes one lookup there. So the
  symbolizer's arena, its map of the objects and its cache exist before the
  first report.

Both reports name their frames through the stack-trace code they share
(`apps/umbra/stack_trace.h`). Some parts stay as ADR 0033 and
CONTRIBUTING.md describe them:

- the stack walk;
- the request each thread answers;
- the `objects:` list with the build IDs;
- `llvm-symbolizer`, which still adds files and lines from the debug info.

## What Abseil was checked to do

Abseil 20260817.0, `absl/debugging/symbolize_elf.inc` and
`absl/base/internal/low_level_alloc.cc`:

- **No `malloc`.** Abseil's signal-safe arena, `LowLevelAlloc` over
  `mmap`, holds the symbolizer's state. It also holds the map of the
  objects, the cache of names and the buffers. The arena's lock is a spin
  lock taken with every signal blocked. So a handler never interrupts the
  thread that holds it. Another thread that holds it lets go within the
  allocation. Each lookup takes the cached symbolizer with an atomic
  exchange. When another thread has it, the lookup makes a second one. The
  symbolizer calls `open`, `pread`, `read` and `close`, and `snprintf`,
  `memchr`, `memmove` and `strncpy`. glibc implements these without
  allocating or locking.
- **Objects loaded later are found.** The symbolizer reads the map of the
  objects from `/proc/self/task/<pid>/maps`. It reads the map again when an
  address lies in no object of the map. So the GPU module, which umbra
  loads with `dlopen`, is named.
- **The demangler leaves out function parameters and template
  arguments**, as `<>`. It keeps the scopes, lambdas and
  `(anonymous namespace)`:
  `umbra::device::cpu::internal::RenderBatches()::$_0::operator()()::{lambda()#1}::operator()()`.
  The longest names of a debug build's report are about 110 characters.
  `llvm-symbolizer` gives the whole signature.
- **Its stack use is bounded.** The demangler's recursion stops at 256
  levels, and the buffers it reads into are small. A crash report on the
  64 KiB alternate signal stack names its frames.

## Cost

A report of 74 threads takes about 0.2 seconds, from the signal to its
last line. That is on the debug build, whose `umbra` has about 2 MB of
`.symtab` and 12.5 MB of `.strtab`. It is within the three seconds that a
thread has to answer. Each name not in the cache scans the object's symbol
table through a buffer of 1 KiB. The threads of a pool share most of their
frames, and the cache keeps those.

## Abseil, a new dependency

Abseil is a submodule, `third_party/abseil-cpp`, at an LTS release tag,
under the Apache License 2.0. The deps image builds it as the other
dependencies, as shared libraries. Its install takes every library it
defines, so it is built whole. umbra links `absl::symbolize` alone. The 17
libraries that it needs go into a release, and no others. Nothing else of
Abseil is used.

## Considered options

- **Demangling outside the process with `c++filt`.** The reports are read
  where they are written, by a person who has no build at hand.
- **A `.symtab` reader of umbra's own, with Abseil's `Demangle` alone.**
  It would be the code Abseil's symbolizer already is, maintained by
  umbra.
- **A patch to LLVM's `ItaniumDemangle.h`.** Its `PODSmallVector` and
  `OutputBuffer` grow with `std::malloc` and `std::realloc`, which a
  handler cannot call.
- **A demangler copied into umbra.** The same code as Abseil's, without
  its updates.
- **Loading the symbol tables at startup**, outside any handler. It would
  cost memory for the life of every process. It would miss the objects
  loaded later with `dlopen`, the GPU module among them.
- **Abseil's stack walk and failure signal handler** (`GetStackTrace`,
  `InstallFailureSignalHandler`). Abseil's walk follows frame pointers on
  x86-64, and umbra and its dependencies are built without them. The walk
  also starts from the handler, not from the registers the signal
  interrupted. Starting from those registers is what avoids the arm64
  FEAT_FPAC fault of ADR 0033.

## Consequences

- A report names umbra's functions where it is written: in a terminal, a
  worker's log or a container's log.
- The release image carries 17 small Abseil libraries, and the deps image
  builds one more dependency.
- A file and line still need `llvm-symbolizer` and the debug info of the
  build that wrote the report.
- A name that Abseil cannot demangle is written mangled.
