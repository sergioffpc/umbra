# An agent file for each module

umbra has one file of instructions for agents, the `CLAUDE.md` at the
repository's root. A module of `src/` has no agent file of its own: no
`CLAUDE.md` beside its sources, none beside its public headers or its tests
that imports another, and no path-scoped rule under `.claude/rules/`.

## Why this is out of scope

The request was for a short file per module that an agent would have in
context when it works there, saying what the module is, which ADRs govern
it, where its tests are and what it must not depend on. Each of the four
already has an owner, and a file per module would be a copy of all four:

- **What the module is** is in `src/<module>/README.md`, which
  CONTRIBUTING.md requires every module to have.
- **Where its tests are** is one convention for every module:
  `tests/<module>/`, built as `umbra_<module>_tests`. It is one line of the
  root `CLAUDE.md`, not a line per module.
- **What it must not depend on** is checked by a tool:
  `python3 -m forge lint --only modules` fails when a module reaches a
  target it must stay apart from. An agent that breaks the rule is told so
  by the lint, with the edge named.
- **Which ADRs govern it** is the index of the ADRs by module in the root
  `CLAUDE.md`, which a validator keeps complete.

What a file per module would add is only that its text loads by itself. It
would not even do that for a whole module: a module's files are spread
over `src/<module>/`, `include/umbra/<module>/` and `tests/<module>/`, and
a `CLAUDE.md` in the first is not loaded for a header in the second. Covering
all three takes either three files per module or a rule under
`.claude/rules/`, a third thing of `.claude/` to commit.

The price is eleven files that each repeat a README, a section of
`docs/architecture.md` and a table of forge, with a validator to keep the
copies from drifting. umbra keeps one owner for each fact and points at it;
the root `CLAUDE.md` tells an agent to read a module's `README.md` before
it changes the module.

This is worth reopening with a concrete case in hand: agents that keep
breaking a rule of one module that its README does not state. The first
answer then is to state it in the README.

## Prior requests

- #728: "A short CLAUDE.md in each module of src/"
