# The contract group is named shared

This decision revises
docs/adr/0075-modules-are-grouped-by-component.md, in one name. The group
`contract` is `shared`. Its modules, its place in the layers and what it
holds stay as that record decided.

## Why

ADR 0075 named the group `contract`, for what umbra's parts agree on. Two
things spoke against the name.

- **The word had a second meaning.** In umbra a contract is what a function
  asks of its caller, and what it promises in return
  (`include/umbra/base/core/safety.h`). `GLOSSARY.md` defines it so, and
  `CONTRIBUTING.md` has a section, "Contracts", on it. The release image
  keeps a contract too (`forge/release_image.py`). A reader who met
  `contract::film::FilmLayout` could take it for the contract of a function.
- **The name said less than the group holds.** An agreement is a set of
  types and conventions. But the group holds code that runs: `pass` divides
  the work, `film` joins films, and `metric` writes the report. Both
  processes run that code. They do not only agree on it.

## The decision

The group is named `shared`. It holds what umbra's parts share: the types
that pass between them, and the code that more than one of them runs.

| | Before | After |
| --- | --- | --- |
| Directories | `src/contract/`, `include/umbra/contract/`, `tests/contract/` | `src/shared/`, `include/umbra/shared/`, `tests/shared/` |
| Namespace | `umbra::contract::<module>` | `umbra::shared::<module>` |
| Target | `umbra_contract_<module>` | `umbra_shared_<module>` |

The seven modules keep their names: `product`, `film`, `pass`, `metric`,
`stage_identity`, `stage_digest` and `prim`. The order of the layers is
`base ← shared ← render/backend ← device ← render/frontend` and
`shared ← network ← coordinator`. `forge/modules.py` and
`checks/namespace.py` hold the group under its name.

The name covers both kinds of sharing that ADR 0075 describes. The two
processes share `product`, `film`, `pass`, `metric` and `stage_identity`.
Inside a render node, the render frontend, the render backend and the
devices share `prim`.

ADR 0075 rejected `shared` as one group for `contract` and `base`
together. That reason stands, and `base` stays a group of its own: it
knows nothing of rendering. The same record wanted a reader to see from
the path that a change to the group is a change to an agreement. The path
still says it: a file under `shared/` is read by more than one part, so a
change to it reaches them all.

## Considered options

- **Keep `contract`.** Nothing changes. But the word keeps its two
  meanings.
- **`cluster`.** The glossary's word for a coordinator node and its render
  nodes. But `prim` is shared inside one render node, not across the
  cluster, and `network/discovery` uses the word for a cluster's name.
- **`protocol`.** A protocol is the data and the rules that two sides
  follow. But `network/protocol` is a module, and the glossary defines the
  word for it.
- **`interprocess`.** It says where the code lies. But it reads as the
  mechanism that joins two processes, which is `network/transport`, and it
  leaves out `prim`.
- **`exchange`.** It says what passes between the parts. But part of the
  group is kept in the checkpoint, and part of it is code that runs.

## Consequences

- The paths, namespaces and targets of the seven modules change. No file
  format and no message changes: the name is in no checkpoint, no report
  and no message.
- `contract` has one meaning in umbra's code: what a function asks and
  promises.
- A qualifier is two letters shorter.
- `shared::` stands beside `std::shared_ptr` in some files. They differ by
  their namespace, and the compiler never confuses them.
