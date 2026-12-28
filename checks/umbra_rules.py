# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Which of umbra's own rules fail the lint, and which only warn.

Some of umbra's rules are about the meaning of the code, such as "no
parameter is a bool". A search of the text cannot check them: a type may hide
behind an alias, and a word may stand in a comment. clang-tidy can. It parses
a translation unit as the compiler does, and its custom checks search the
result, a tree of declarations and expressions with their types, for a
pattern. Each rule is one custom check of ``.clang-tidy``, a query of
clang-query's matchers that names what the rule forbids. clang-tidy reports a
match as ``custom-<rule>``, in the same parse as its own checks.

The rules, and where a match fails the lint rather than only warns:

  rule                    what it matches                      fails in
  umbra-bool-parameter    a parameter that is a bool           all code
  umbra-bool-field        a data member that is a bool         all code
  umbra-predicate-name    a function that returns a bool and   all code
                          is not named Is, Has, Can...
  umbra-raw-arithmetic    a raw number in a public header      all code
  umbra-unit-geometry     a raw number named for an angle or   GEOMETRY_PATHS
                          a length
  umbra-unit-time         a raw number named for a duration    all code
                          or a time
  umbra-unit-identity     a raw integer named for an           all code it
                          identity, an index or a count        reads
  umbra-unit-field,       a raw number or string named for     nowhere
  umbra-unit-parameter,   any other unit or role
  umbra-unit-return

Why raw numbers. A number such as ``float cone_angle`` does not say whether it
is in degrees or in radians, and the compiler accepts either. A type for each
unit does say, and the compiler then rejects the wrong one
(docs/adr/0069-quantities-carry-their-unit.md, rule 10). The unit rules find
the raw numbers by their names. They only warn where the code still holds raw
numbers for its quantities. umbra-raw-arithmetic does not look at the name:
it matches every raw number that is a member or a parameter in a public
header.

Where each decision lives:

- The queries in ``.clang-tidy`` leave out the code a rule exempts: the
  bridges to the dependencies and the encoders of the wire and of the files,
  for the unit rules; the bridges, base/quantity and the wire's frame, for
  umbra-raw-arithmetic. They also decide which of two rules speaks. A raw
  integer named for a frame matches umbra-unit-identity, and one of the last
  three rules too. umbra-unit-identity reads only the modules whose
  identities are typed, and there the general rule leaves the declaration to
  it. Elsewhere the general rule speaks, and warns.
- ``WarningsAsErrors`` in ``.clang-tidy`` makes every rule fail but
  umbra-unit-geometry and the general unit rules, which clang-tidy reports
  as warnings.
- This module makes umbra-unit-geometry fail in GEOMETRY_PATHS. A custom
  check has one severity in all the files it reads, so this one rule's
  choice by file is made here, from clang-tidy's output.

A NOLINT with a reason suppresses one match, as for any check of clang-tidy:
``// NOLINT(custom-umbra-<rule>): <reason>``. umbra-raw-arithmetic takes
none: ``checks.nolint`` rejects one that names it, so the list of exceptions
in its query is the only one.
"""

from collections.abc import Iterable

from checks import report

# The rule of the angles and the lengths, as clang-tidy names it.
GEOMETRY_RULE = "custom-umbra-unit-geometry"
# The modules whose angles and lengths carry their units: GEOMETRY_RULE fails
# in them. "render/frontend" stands for every module of that group.
GEOMETRY_MODULES = (
    "base/math",
    "render/backend/camera",
    "render/backend/density",
    "render/backend/integrator",
    "render/backend/light",
    "render/backend/pixel",
    "render/backend/sampler",
    "render/backend/spectrum",
    "render/frontend",
)
# The directories of those modules' sources and public headers. The frame
# render is the one file of device/pipeline where GEOMETRY_RULE fails too.
GEOMETRY_PATHS = tuple(
    f"{parent}/{module}/"
    for module in GEOMETRY_MODULES
    for parent in ("src", "include/umbra")
) + (
    "src/device/pipeline/frame_render.",
    "include/umbra/device/pipeline/frame_render.",
)


def fails(warning: report.Failure) -> bool:
    """Returns whether a warning of clang-tidy fails the lint all the same.

    Args:
        warning: A finding that clang-tidy reported as a warning, with its
            file relative to the repository root.
    """
    return (
        warning.rule == GEOMETRY_RULE
        and warning.file is not None
        and warning.file.startswith(GEOMETRY_PATHS)
    )


def partition(
    warnings: Iterable[report.Failure],
) -> tuple[list[report.Failure], list[report.Failure]]:
    """Returns the warnings that fail and those that only warn.

    Args:
        warnings: The findings that clang-tidy reported as warnings.
    """
    found = list(warnings)
    return [w for w in found if fails(w)], [w for w in found if not fails(w)]
