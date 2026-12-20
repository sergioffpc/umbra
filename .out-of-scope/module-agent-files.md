# An agent file for each module

umbra has one file of instructions for agents: the `CLAUDE.md` at the
repository's root. A module of `src/` has no agent file of its own:

- no `CLAUDE.md` beside its sources;
- no `CLAUDE.md` beside its public headers or its tests that imports
  another;
- no path-scoped rule under `.claude/rules/`.

## Why this is out of scope

The request asked for a short file per module, in an agent's context when
the agent works there. The file would say four things: what the module is,
which ADRs govern it, where its tests are and what it must not depend on.
Each of the four has an owner, so a file per module would copy all four:

- **What the module is** is in `src/<group>/<module>/README.md`. CONTRIBUTING.md
  requires every module to have one.
- **Where its tests are** follows one convention for every module:
  `tests/<group>/<module>/`, built as `umbra_<group>_<module>_tests`. That
  is one line of the root `CLAUDE.md`, not a line per module.
- **What it must not depend on** is checked by a tool.
  `python3 -m forge lint --only modules` fails when a module reaches a
  target it must stay apart from. The lint tells an agent that breaks the
  rule, and names the edge.
- **Which ADRs govern it** is in the root `CLAUDE.md`, in the index of the
  ADRs by module. A validator keeps that index complete.

A file per module adds only one thing: its text loads by itself. Even that
fails for a whole module. A module's files lie in three places:
`src/<group>/<module>/`, `include/umbra/<group>/<module>/` and
`tests/<group>/<module>/`. A
`CLAUDE.md` in the first is not loaded for a header in the second. Covering
all three takes three files per module. The alternative, a rule under
`.claude/rules/`, is a third kind of `.claude/` file to commit.

The price is twelve files. Each would repeat a README, a section of
`docs/architecture.md` and a table of forge. A validator would have to keep
the copies from drifting. umbra keeps one owner for each fact and points at
it. The root `CLAUDE.md` tells an agent to read a module's `README.md`
before the agent changes the module.

A concrete case would justify reopening this request. Such a case is agents
that keep breaking a rule of one module that its README does not state.
The first answer then is to state the rule in the README.

## Prior requests

- #728: "A short CLAUDE.md in each module of src/"
