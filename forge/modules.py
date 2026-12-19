# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The target graph (modules, executables, tests) must be acyclic.

CMake accepts cycles between static libraries. So this command checks the
graph that the debug configure writes with --graphviz, in build/graph/. It
prints every edge of the graph, and reports a cycle with the targets along
it. It makes two more checks:

- No module reaches a target that it must stay apart from. APART holds the
  rules that docs/architecture.md (Level 1) states and explains. Examples
  are no OpenUSD below the render delegate, and no bridge under `device`.
- Only tests and benchmarks reach test-only code. That is a test-support
  library (umbra_add_test_support), FuzzTest, or RE2. FuzzTest is the
  framework of the property tests, and links RE2. No code that umbra ships
  exists only for the tests (Testing policy in CONTRIBUTING.md).

Usage: python3 -m forge lint --only modules
"""

import argparse
from collections.abc import Iterable, Sequence
import fnmatch
import re

from checks import git
from forge import github

GRAPH = "build/graph/umbra.dot"
# Each dependency edge ends in a comment: // <target> -> <target>.
EDGE = re.compile(
    r'^\s*"node[0-9]+" -> "node[0-9]+".*// (?P<source>.+) -> (?P<target>.+)$'
)


# Hydra's libraries, which only the render delegate links.
HYDRA = ("hd", "hdsi", "hdx", "hf", "usdImaging")
# OpenUSD's libraries, Hydra's among them, and umbra's bridge to OpenUSD.
# The list holds the pxr targets that umbra links and those below them. A
# pxr target that umbra starts to link joins the list.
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
    "umbra_ext_usd",
)
# What a module below the render delegate must not reach.
BELOW_DELEGATE = OPENUSD + ("umbra_delegate",)
# The devices' backends, which only a render node creates.
DEVICE_BACKENDS = ("umbra_device_cpu", "umbra_device_gpu")
# Every bridge module, as an fnmatch pattern.
BRIDGES = ("umbra_ext_*",)
# The single-source rendering modules. They lie between `device` and the
# devices' backends
# (docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md).
RENDERING = (
    "umbra_camera",
    "umbra_film",
    "umbra_integrator",
    "umbra_light",
    "umbra_material",
    "umbra_sampling",
    "umbra_spectrum",
)

# The targets that each module must not reach, directly or through others,
# by name or fnmatch pattern.
APART: dict[str, tuple[str, ...]] = {
    "umbra_coordinator": HYDRA
    + ("umbra_delegate",)
    + DEVICE_BACKENDS
    + RENDERING,
    "umbra_delegate": ("umbra_remote",),
    "umbra_remote": HYDRA + ("umbra_delegate",),
    "umbra_resume": HYDRA + ("umbra_delegate",),
    "umbra_core": BELOW_DELEGATE,
    # umbra's math types, under every module: Imath and core only.
    "umbra_math": BELOW_DELEGATE
    + BRIDGES
    + (
        "umbra_cluster",
        "umbra_coordinator",
        "umbra_device*",
        "umbra_discovery",
        "umbra_movie",
        "umbra_remote",
        "umbra_render",
        "umbra_resume",
    )
    + RENDERING,
    "umbra_render": BELOW_DELEGATE + RENDERING,
    "umbra_device": BELOW_DELEGATE + BRIDGES + RENDERING,
    # The rendering modules lie below the devices' backends, and over no
    # bridge. Both clang and nvcc compile their code.
    **{
        module: BELOW_DELEGATE + BRIDGES + DEVICE_BACKENDS
        for module in RENDERING
    },
    "umbra_device_cpu": BELOW_DELEGATE,
    "umbra_device_gpu": BELOW_DELEGATE,
    # The Embree bridge stands on core and math alone. The CPU device
    # converts the light shapes' rays and hits itself.
    "umbra_ext_embree": ("umbra_device*",) + RENDERING,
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
        # A depth-first search. It keeps the path from the root, and for each
        # target on the path, the successors not visited yet.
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
        if any(fnmatch.fnmatchcase(target, test) for test in TEST_TARGETS):
            continue
        crossed = crossing(reached(pairs, target), TEST_ONLY)
        if crossed:
            found[target] = crossed
    return found


def main(argv: Sequence[str] | None = None) -> int:
    """Configures the debug preset and checks its target graph.

    Args:
        argv: The arguments without the program name; there are none.

    Returns:
        The process exit status:
        - 0 when the graph is acyclic, every module stays apart from what
          APART says, and only tests and benchmarks reach test-only code;
        - the configure's status when the configure fails;
        - 1 on a cycle, or on a target that reaches what it must not.
    """
    argparse.ArgumentParser(description=__doc__.splitlines()[0]).parse_args(
        argv
    )
    status = git.call(
        ["cmake", "--preset", "debug", f"--graphviz={GRAPH}"], quiet=True
    ).returncode
    if status:
        return status
    pairs = edges((git.REPO_ROOT / GRAPH).read_text(encoding="utf-8"))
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
    for module, apart in APART.items():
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
    return status
