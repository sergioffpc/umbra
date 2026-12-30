# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The target graph (modules, executables, tests) must be acyclic.

This file owns the module graph: which modules of umbra may use which.

The problem. umbra's C++ is cut into modules. A module is a directory of
src/, such as src/render/backend/sampler. A module depends on another when
its code uses the other's. Suppose that any module could use any other. Each
would soon need most of the rest. No one could read, test or change one
module without the others. Two modules that need each other are the worst
case: neither can be understood, or built, before the other.

The solution. Draw each dependency as an arrow, from a module to the one it
uses. The modules and their arrows form a graph. Two rules hold it:

- The arrows form no cycle: whoever follows them never comes back to where
  they started. Such a graph is called acyclic.
- The modules lie in groups, and an arrow leads to a module of the same
  group, or of a group below it:

    render/frontend      denoise
           │                │
           ▼                ▼
        device        coordinator
           │               │
           ▼               ▼
    render/backend      network     movie
           │               │          │
           └───────┬───────┘          │
                   ▼                  │
               contract               │
                   │                  │
                   └─────▶ base ◀─────┘

A group reaches every group along its arrows. So device reaches
render/backend, contract and base. It reaches neither coordinator nor
network. GROUPS and BELOW hold the groups and their order, and
docs/architecture.md (Level 1) explains them.

Where the graph comes from. CMake builds umbra. What it builds is a target:
the library of a module, an executable or a test. CMake accepts a cycle
between libraries like these, so this command looks for one itself. It
configures the debug build, and reads two files that the configure writes:

- build/graph/umbra.dot, from CMake's option --graphviz. It holds the links:
  a target links a library when the library's code goes into it.
- build/debug/unlinked-edges.txt, from UmbraModules.cmake. It holds the
  dependencies without a link, which --graphviz leaves out. They come from
  the loadable modules, libraries that umbra opens as it runs, and from the
  bridges marked LOADABLE. Both see the headers of the modules in their
  HEADERS. A loadable module also compiles sources of other modules.

Both kinds are arrows of the one graph, and obey the same rules. The command
prints every arrow. Then it makes these checks:

1. The graph has no cycle. If it has one, the command names the targets
   along it, and stops.
2. No module reaches a group that its own group does not stand on. A target
   reaches another when a path of arrows leads to it, however long.
3. No module reaches a target that it must stay apart from. APART holds
   these rules, which docs/architecture.md (Level 1) states. For example,
   only the render frontend reaches Hydra, and the render backend reaches
   no bridge.
4. Only tests and benchmarks reach test-only code. That is a test-support
   library (umbra_add_test_support), or FuzzTest, the framework of the
   property tests, or RE2, which FuzzTest links. No code that umbra ships
   exists only for the tests (Testing policy in CONTRIBUTING.md).
5. A module includes its own headers, and those of the modules it depends on
   directly. A module's files are those under src/<module>/ and
   include/umbra/<module>/. The include "umbra/<module>/<header>.h" names
   the module it is of. The program's files, under apps/umbra/, are held to
   the same rule, each by the target that compiles it.

The program. apps/umbra/ builds the executable umbra and the libraries it
links, umbra_app_diagnostics and umbra_app_stats. They stand above every
group, so they may reach any module, and no group or APART rule holds of
them. Check 5 holds of their files: a file includes the headers of the
modules its own target depends on directly. The debug configure's
compile_commands.json says which target compiles each source file. A header
belongs to the target of the source file with its name, and a header
without one, as program.h, to the executable.

Why check 5 says directly. Suppose that a uses b, and b uses c. The build
then lets a include c's headers, though a never says that it needs c. When b
stops using c, a stops building, and nobody changed a.

A rule must also be about something. A rule that names a module which has
another name by now matches nothing, so it always passes and protects
nothing. The command therefore reports a rule that names no target of the
graph, and an arrow without a link that leads to none.

Usage: python3 -m forge lint --only modules
"""

import argparse
from collections.abc import Iterable, Sequence
import fnmatch
import json
import pathlib
import re

from checks import git
from checks import sources
from forge import github

GRAPH = "build/graph/umbra.dot"
# An edge is an arrow of the graph. CMake numbers the targets, and writes an
# edge between two numbers. The names follow in a comment:
# // <target> -> <target>.
EDGE = re.compile(
    r'^\s*"node[0-9]+" -> "node[0-9]+".*// (?P<source>.+) -> (?P<target>.+)$'
)
# Each target is a node labelled with its name, then its alias if it has
# one, after an escaped line break.
NODE = re.compile(r'^\s*"node[0-9]+" \[ label = "(?P<target>[^"\\]+)')
# The edges that link nothing, one per line: <target> <module's target>. The
# debug configure writes them in its build tree.
UNLINKED = "build/debug/unlinked-edges.txt"
# An include of a module's header: umbra/<module>/<header>.h.
INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]umbra/(?P<header>[^">]+)[">]')
# The roots of a module's files, each followed by the module's path.
MODULE_ROOTS = ("src/", "include/umbra/")
# The root of the program's files, and its executable, the target of a
# header that no source file of the program shares its name with.
APP_ROOT = "apps/umbra/"
APP_EXECUTABLE = "umbra"
# The compile commands of the debug build, one per source file.
COMPILE_COMMANDS = "build/debug/compile_commands.json"
# The directory of a target's object files in a compile command's output:
# .../CMakeFiles/<target>.dir/<file>.o.
OBJECT_DIRECTORY = re.compile(r"/CMakeFiles/(?P<target>[^/]+)\.dir/")


# The libraries of Hydra, the part of OpenUSD that hands a scene to a
# renderer. Only the render frontend links them.
HYDRA = ("hd", "hdsi", "hdx", "hf", "usdImaging")
# OpenUSD's libraries, Hydra's among them. The list holds the pxr targets
# that umbra links and those below them. A pxr target that umbra starts to
# link joins the list.
OPENUSD = HYDRA + (
    "ar",
    "arch",
    "cameraUtil",
    "gf",
    "hio",
    "js",
    "kind",
    "pcp",
    "plug",
    "pxOsd",
    "sdf",
    "tf",
    "trace",
    "ts",
    "usd",
    "usdGeom",
    "usdLux",
    "usdRender",
    "usdShade",
    "usdVol",
    "vt",
    "work",
)
# Every bridge module: a module that wraps one library that umbra uses. The
# name is an fnmatch pattern, where * stands for any text.
BRIDGES = ("umbra_base_bridge_*",)

# The groups of modules, each with the fnmatch pattern of its modules'
# targets. A module's target is named for its directory:
# src/render/backend/sampler builds umbra_render_backend_sampler.
GROUPS: dict[str, str] = {
    "base": "umbra_base_*",
    "contract": "umbra_contract_*",
    "network": "umbra_network_*",
    "coordinator": "umbra_coordinator_*",
    "render/backend": "umbra_render_backend_*",
    "device": "umbra_device_*",
    "render/frontend": "umbra_render_frontend_*",
    "movie": "umbra_movie",
    "denoise": "umbra_denoise",
}
# The groups each group stands on. A module reaches its own group and these
# alone. The render frontend stands on the devices, and the devices on the
# render backend. The coordinator stands on the network. Neither side
# reaches the other.
BELOW: dict[str, tuple[str, ...]] = {
    "base": (),
    "contract": ("base",),
    "network": ("contract", "base"),
    "coordinator": ("network", "contract", "base"),
    "render/backend": ("contract", "base"),
    "device": ("render/backend", "contract", "base"),
    "render/frontend": ("device", "render/backend", "contract", "base"),
    "movie": ("base",),
    "denoise": ("coordinator", "contract", "base"),
}

# What a module of base other than a bridge must not reach: OpenUSD and
# every bridge. It holds of each such module of the graph, whatever its name.
BASE_APART = OPENUSD + BRIDGES

# The targets that modules must not reach, directly or through others,
# beyond the order of the groups. A key and a value are each a name or an
# fnmatch pattern. A rule holds of every module that its key matches.
APART: dict[str, tuple[str, ...]] = {
    # Hydra is linked by the render delegate, and by the commit and the
    # session that stand on it. The rest of the render frontend holds none.
    "umbra_render_frontend_ies": HYDRA,
    "umbra_render_frontend_scene": HYDRA,
    "umbra_render_frontend_subdivision": HYDRA,
    # No bridge holds Hydra: the bridge to OpenUSD reads the stage without it.
    "umbra_base_bridge_*": HYDRA,
    # OpenUSD is under the render frontend, the bridge to it, and the run of
    # a coordinator node, which reads the stage's render settings. BASE_APART
    # holds what the other modules of base stay apart from.
    "umbra_contract_*": OPENUSD,
    "umbra_network_*": OPENUSD,
    "umbra_coordinator_checkpoint": OPENUSD,
    "umbra_coordinator_directory": OPENUSD,
    "umbra_coordinator_image": OPENUSD,
    "umbra_coordinator_run": HYDRA,
    "umbra_device_*": OPENUSD,
    "umbra_movie": OPENUSD,
    "umbra_denoise": OPENUSD,
    # The render backend stands on no bridge. Both clang and nvcc compile
    # its code.
    "umbra_render_backend_*": OPENUSD + BRIDGES,
    # What a device's code reads of the contract stands on no bridge, and
    # neither do a device's check and its memory. The stage identity's values
    # stand on none either: the network carries them without computing them.
    "umbra_contract_film": BRIDGES,
    "umbra_contract_pass": BRIDGES,
    "umbra_contract_prim": BRIDGES,
    "umbra_contract_product": BRIDGES,
    "umbra_contract_stage_identity": BRIDGES,
    "umbra_device_memory": BRIDGES,
    "umbra_device_validation": BRIDGES,
}


# The test-only code, and the targets that may reach it. The test-only code:
# - the test-support libraries of tests/<module>/ (umbra_add_test_support);
# - FuzzTest's libraries and RE2, which umbra_add_test's FUZZTEST links.
# The targets that may reach it: the tests, their main() objects, the
# benchmarks and the test-only libraries themselves.
TEST_SUPPORT = "umbra_*_test_support"
TEST_ONLY = (TEST_SUPPORT, "fuzztest::*", "re2::*")
TEST_TARGETS = (
    "*_tests",
    "umbra_test_main*",
    "*_benchmarks",
    "umbra_benchmark_*",
    *TEST_ONLY,
)


def edges(dot: str) -> list[tuple[str, str]]:
    """Returns the dependency edges of a Graphviz file that CMake wrote."""
    return [
        (match["source"], match["target"])
        for match in map(EDGE.match, dot.splitlines())
        if match is not None
    ]


def nodes(dot: str) -> set[str]:
    """Returns the targets of a Graphviz file that CMake wrote."""
    return {
        match["target"]
        for match in map(NODE.match, dot.splitlines())
        if match is not None
    }


def unlinked_edges(text: str) -> list[tuple[str, str]]:
    """Returns the edges that link nothing, as the configure wrote them.

    Args:
        text: The edges, one per line: a target and a module's target.

    Returns:
        The edges, sorted, each once.
    """
    pairs = set()
    for line in text.splitlines():
        if line.strip():
            source, target = line.split()
            pairs.add((source, target))
    return sorted(pairs)


def find_cycle(pairs: Iterable[tuple[str, str]]) -> list[str]:
    """Returns the targets along a cycle of the graph.

    An edge from a target to itself orders nothing and is not a cycle.

    Args:
        pairs: The edges, from a target to a target it depends on.

    Returns:
        The targets of a cycle, in order; empty when the graph is acyclic.
    """
    successors: dict[str, list[str]] = {}
    for source, target in pairs:
        successors.setdefault(target, [])
        if source != target:
            successors.setdefault(source, []).append(target)
    done: set[str] = set()
    for root, targets in successors.items():
        if root in done:
            continue
        # A depth-first search: from each target, it goes on to one that the
        # target depends on, as deep as it can, and then steps back.
        # - `path` holds the targets from the root to where the search is.
        # - `pending` holds, for each target of the path, the dependencies
        #   that the search has still to visit.
        # - `done` holds the targets that the search has left. No cycle goes
        #   through them.
        # A dependency that is on the path already closes a cycle.
        path = [root]
        pending = [iter(targets)]
        while path:
            target = next(pending[-1], None)
            if target is None:
                done.add(path.pop())
                pending.pop()
            elif target in path:
                return path[path.index(target) :]
            elif target not in done:
                path.append(target)
                pending.append(iter(successors[target]))
    return []


def reached(pairs: Iterable[tuple[str, str]], root: str) -> set[str]:
    """Returns the targets `root` depends on, directly or through others.

    Args:
        pairs: The edges, from a target to a target it depends on.
        root: The target whose dependencies to follow.

    Returns:
        Every target reachable from `root`, without `root` itself.
    """
    successors: dict[str, list[str]] = {}
    for source, target in pairs:
        successors.setdefault(source, []).append(target)
    seen: set[str] = set()
    pending = list(successors.get(root, []))
    while pending:
        target = pending.pop()
        if target not in seen and target != root:
            seen.add(target)
            pending.extend(successors.get(target, []))
    return seen


def dependents(
    pairs: Iterable[tuple[str, str]], roots: Iterable[str]
) -> set[str]:
    """Returns the targets that depend on any of the roots, with them.

    Args:
        pairs: The edges, from a target to a target it depends on.
        roots: The targets whose dependents to follow.

    Returns:
        The roots and every target that depends on one, directly or through
        others.
    """
    predecessors: dict[str, list[str]] = {}
    for source, target in pairs:
        predecessors.setdefault(target, []).append(source)
    found = set(roots)
    pending = list(found)
    while pending:
        for source in predecessors.get(pending.pop(), ()):
            if source not in found:
                found.add(source)
                pending.append(source)
    return found


def crossing(targets: Iterable[str], apart: Iterable[str]) -> list[str]:
    """Returns the targets a module reaches but must stay apart from.

    Args:
        targets: The targets the module reaches.
        apart: The names or fnmatch patterns of the targets it must not.

    Returns:
        The targets that match a name or pattern of `apart`, sorted.
    """
    patterns = tuple(apart)
    return sorted(
        target
        for target in targets
        if any(fnmatch.fnmatchcase(target, pattern) for pattern in patterns)
    )


def is_test_target(target: str) -> bool:
    """Says whether a target is a test, a benchmark or their support."""
    return any(fnmatch.fnmatchcase(target, test) for test in TEST_TARGETS)


def modules_of(targets: Iterable[str], pattern: str) -> list[str]:
    """Returns the module targets that a name or fnmatch pattern matches.

    Args:
        targets: The targets of the graph.
        pattern: A target's name, or an fnmatch pattern of names.

    Returns:
        The matching targets, sorted, without the tests, the benchmarks and
        their support.
    """
    return sorted(
        target
        for target in targets
        if fnmatch.fnmatchcase(target, pattern) and not is_test_target(target)
    )


def group_of(target: str) -> str | None:
    """Returns the group whose pattern a target matches, if any."""
    for group, pattern in GROUPS.items():
        if fnmatch.fnmatchcase(target, pattern):
            return group
    return None


def is_bridge(target: str) -> bool:
    """Says whether a target is a bridge to a dependency."""
    return any(fnmatch.fnmatchcase(target, bridge) for bridge in BRIDGES)


def groups_apart(group: str) -> tuple[str, ...]:
    """Returns the patterns of the groups that `group` does not stand on."""
    return tuple(
        pattern
        for other, pattern in GROUPS.items()
        if other != group and other not in BELOW[group]
    )


def rules(targets: Iterable[str]) -> dict[str, tuple[str, ...]]:
    """Returns what each module of the graph must not reach.

    Args:
        targets: The targets of the graph.

    Returns:
        Each module target that a group or a key of APART matches, with the
        names and patterns of the targets it must stay apart from: the
        groups its own does not stand on, what BASE_APART adds to a module
        of base that is no bridge, and what APART adds.
    """
    names = sorted(set(targets))
    found: dict[str, tuple[str, ...]] = {}
    for group, pattern in GROUPS.items():
        for module in modules_of(names, pattern):
            found[module] = groups_apart(group)
    for module in modules_of(names, GROUPS["base"]):
        if not is_bridge(module):
            found[module] += BASE_APART
    for key, apart in APART.items():
        for module in modules_of(names, key):
            found[module] = found.get(module, ()) + apart
    return found


def naming_nothing(targets: Iterable[str]) -> list[str]:
    """Returns the names and patterns of the rules that match no target.

    A rule about a target that the graph does not hold passes whatever the
    graph is. The names of OpenUSD's libraries are left out: a build links
    those it needs.

    Args:
        targets: The targets of the graph.

    Returns:
        The patterns of GROUPS, the keys of APART, the umbra targets in
        its values and the program's executable that match no module
        target, sorted.
    """
    names = sorted(set(targets))
    patterns = set(GROUPS.values()) | set(APART) | {APP_EXECUTABLE}
    for apart in APART.values():
        patterns.update(name for name in apart if name.startswith("umbra_"))
    return sorted(
        pattern for pattern in patterns if not modules_of(names, pattern)
    )


def reaching_test_only(
    pairs: Sequence[tuple[str, str]],
) -> dict[str, list[str]]:
    """Returns the targets other than tests that reach test-only code.

    Args:
        pairs: The edges, from a target to a target it depends on.

    Returns:
        Each target that reaches a test-support library, FuzzTest or RE2,
        with the libraries it reaches. Tests, benchmarks and their support
        are left out.
    """
    found = {}
    for target in sorted({source for source, _ in pairs}):
        if is_test_target(target):
            continue
        crossed = crossing(reached(pairs, target), TEST_ONLY)
        if crossed:
            found[target] = crossed
    return found


def module_directories() -> dict[str, str]:
    """Returns the directory of each module, with the module's target.

    A module is a directory of src/ with a CMakeLists.txt. Its target is
    named for its path: src/render/backend/sampler builds
    umbra_render_backend_sampler.

    Returns:
        Each module's path under src/, as render/backend/sampler, with its
        target's name.
    """
    source_root = git.REPO_ROOT / "src"
    found = {}
    for cmake_file in source_root.rglob("CMakeLists.txt"):
        path = cmake_file.parent.relative_to(source_root).as_posix()
        found[path] = "umbra_" + path.replace("/", "_")
    return found


def module_of(path: str, directories: Iterable[str]) -> str | None:
    """Returns the innermost module whose directory holds a path.

    Args:
        path: A path under a module root, as device/gpu/backend/module.cc.
        directories: The modules' paths.

    Returns:
        The module's path, or None when no module holds `path`.
    """
    holders = [
        directory
        for directory in directories
        if path.startswith(directory + "/")
    ]
    return max(holders, key=len, default=None)


def file_modules(directories: Iterable[str]) -> dict[str, str]:
    """Returns the C++ files of the modules, each with its module.

    Args:
        directories: The modules' paths.

    Returns:
        Each tracked C++ file under src/<module>/ or include/umbra/<module>/,
        with its module's path.
    """
    paths = sorted(directories)
    found = {}
    for file in sources.tracked():
        if not sources.is_cpp(file):
            continue
        for root in MODULE_ROOTS:
            if file.startswith(root):
                module = module_of(file.removeprefix(root), paths)
                if module is not None:
                    found[file] = module
    return found


def app_file_targets(commands: str) -> dict[str, str]:
    """Returns the C++ files of the program, each with its target.

    Args:
        commands: The text of the debug build's compile_commands.json.

    Returns:
        Each tracked C++ file under apps/umbra/, with the target that
        compiles it: for a source file, the target its compile command
        names; for a header, the target of the source file with its name,
        or the executable when there is none.
    """
    compiled = {}
    for entry in json.loads(commands):
        path = pathlib.Path(entry["directory"], entry["file"]).resolve()
        if not path.is_relative_to(git.REPO_ROOT):
            continue
        file = path.relative_to(git.REPO_ROOT).as_posix()
        match = OBJECT_DIRECTORY.search(entry.get("output", ""))
        if file.startswith(APP_ROOT) and match is not None:
            compiled[file] = match["target"]
    found = {}
    for file in sources.tracked():
        if not file.startswith(APP_ROOT) or not sources.is_cpp(file):
            continue
        stem = file.rsplit(".", 1)[0]
        found[file] = compiled.get(
            file, compiled.get(stem + ".cc", APP_EXECUTABLE)
        )
    return found


def file_targets(directories: dict[str, str]) -> dict[str, str]:
    """Returns the C++ files that check 5 holds to, each with its target.

    Args:
        directories: The modules' paths, each with its target.

    Returns:
        The files of the modules and of the program, each with the target
        whose includes it is held to.
    """
    found = {
        file: directories[module]
        for file, module in file_modules(directories).items()
    }
    commands = (git.REPO_ROOT / COMPILE_COMMANDS).read_text(encoding="utf-8")
    found.update(app_file_targets(commands))
    return found


def includes_of(file: str) -> list[tuple[int, str]]:
    """Returns the includes of module headers in a file.

    Args:
        file: The file, relative to the repository root.

    Returns:
        The number of each line that includes umbra/<module>/<header>, with
        the header's path after umbra/.
    """
    text = (git.REPO_ROOT / file).read_text(encoding="utf-8")
    return [
        (number, match["header"])
        for number, match in enumerate(map(INCLUDE.match, text.splitlines()), 1)
        if match is not None
    ]


def stray_includes(
    pairs: Iterable[tuple[str, str]], targets: Iterable[str]
) -> list[tuple[str, str]]:
    """Returns the includes of modules that a module does not depend on.

    A module includes its own headers and those of the modules it depends on
    directly: those it links, those whose headers it sees and those whose
    sources it compiles. A module it reaches only through another is not one
    of them. A file of the program is held to the same rule by its target.
    The files of a module with no target, as the GPU module in a build
    without CUDA, are left out.

    Args:
        pairs: The edges, from a target to a target it depends on.
        targets: The targets of the graph.

    Returns:
        Each include of a module's or the program's file that names a module
        its target does not depend on, or no module, as the file and a
        message, in the order of the files and their lines.
    """
    directories = module_directories()
    names = set(targets)
    allowed: dict[str, set[str]] = {}
    for source, target in pairs:
        allowed.setdefault(source, {source}).add(target)
    found = []
    for file, target in sorted(file_targets(directories).items()):
        if target not in names:
            continue
        for number, header in includes_of(file):
            included = module_of(header, directories)
            if included is None:
                found.append(
                    (
                        file,
                        f"line {number} includes umbra/{header}, which is of"
                        " no module",
                    )
                )
            elif directories[included] not in allowed.get(target, {target}):
                found.append(
                    (
                        file,
                        f"line {number} includes umbra/{header}, of"
                        f" {directories[included]}, which {target} does not"
                        " depend on",
                    )
                )
    return found


def main(argv: Sequence[str] | None = None) -> int:
    """Configures the debug preset and checks its target graph.

    Args:
        argv: The arguments without the program name; there are none.

    Returns:
        The process exit status:
        - 0 when every check of the module's description passes;
        - the configure's status when the configure fails;
        - 1 when a check fails, or when a rule or an edge names no target.
    """
    argparse.ArgumentParser(description=__doc__.splitlines()[0]).parse_args(
        argv
    )
    status = git.call(
        ["cmake", "--preset", "debug", f"--graphviz={GRAPH}"], quiet=True
    ).returncode
    if status:
        return status
    dot = (git.REPO_ROOT / GRAPH).read_text(encoding="utf-8")
    targets = nodes(dot)
    unlinked = unlinked_edges(
        (git.REPO_ROOT / UNLINKED).read_text(encoding="utf-8")
    )
    pairs = edges(dot) + unlinked
    print("Dependencies:")
    for source, target in pairs:
        print(f"  {source} {target}")
    cycle = find_cycle(pairs)
    if cycle:
        targets = " ".join(cycle)
        github.error(
            f"the target graph has a cycle: {targets}",
            title="Module cycle",
        )
        return 1
    print("The target graph is acyclic.")
    status = 0
    for source, target in unlinked:
        if target not in targets:
            github.error(
                f"{source} sees the headers or compiles the sources of"
                f" {target}, which is no target of the graph",
                title="Module boundary",
            )
            status = 1
    for pattern in naming_nothing(targets):
        github.error(
            f"{pattern} names no module of the target graph",
            title="Module boundary",
        )
        status = 1
    for module, apart in rules(targets).items():
        crossed = " ".join(crossing(reached(pairs, module), apart))
        if crossed:
            github.error(
                f"{module} reaches {crossed}, which it must not",
                title="Module boundary",
            )
            status = 1
    for target, crossed in reaching_test_only(pairs).items():
        libraries = " ".join(crossed)
        github.error(
            f"{target} reaches {libraries}, test-only code that only"
            " tests and benchmarks link",
            title="Test-only code",
        )
        status = 1
    for file, message in stray_includes(pairs, targets):
        github.error(message, file=file)
        status = 1
    return status
