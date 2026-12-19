# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""The target graph (modules, executables, tests) must be acyclic.

CMake accepts cycles between static libraries. So this command checks the
graph that the debug configure writes with --graphviz, in build/graph/. It
prints every edge of the graph, and reports a cycle with the targets along
it. It makes three more checks:

- No module reaches a group that its own group does not stand on. GROUPS
  and BELOW hold the groups and their order, which docs/architecture.md
  (Level 1) draws and explains.
- No module reaches a target that it must stay apart from. APART holds
  those rules, which the same section states. Examples are Hydra in the
  render frontend alone, and no bridge under the render backend.
- Only tests and benchmarks reach test-only code. That is a test-support
  library (umbra_add_test_support), FuzzTest, or RE2. FuzzTest is the
  framework of the property tests, and links RE2. No code that umbra ships
  exists only for the tests (Testing policy in CONTRIBUTING.md).

A rule that names no target of the graph is an error: a rule about a
renamed target would hold of nothing, and pass.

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


# Hydra's libraries, which only the render frontend links.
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
# Every bridge module, as an fnmatch pattern.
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
    # The render backend stands on no bridge. Both clang and nvcc compile
    # its code.
    "umbra_render_backend_*": OPENUSD + BRIDGES,
    # What a device's code reads of the contract stands on no bridge, and
    # neither do a device's check and its memory.
    "umbra_contract_film": BRIDGES,
    "umbra_contract_pass": BRIDGES,
    "umbra_contract_prim": BRIDGES,
    "umbra_contract_product": BRIDGES,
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
        The patterns of GROUPS, the keys of APART and the umbra targets in
        its values that match no module target, sorted.
    """
    names = sorted(set(targets))
    patterns = set(GROUPS.values()) | set(APART)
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


def main(argv: Sequence[str] | None = None) -> int:
    """Configures the debug preset and checks its target graph.

    Args:
        argv: The arguments without the program name; there are none.

    Returns:
        The process exit status:
        - 0 when the graph is acyclic, every module stays apart from what
          the order of the groups and APART say, and only tests and
          benchmarks reach test-only code;
        - the configure's status when the configure fails;
        - 1 on a cycle, on a target that reaches what it must not, or on a
          rule that names no target.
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
    targets = {target for pair in pairs for target in pair}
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
    return status
