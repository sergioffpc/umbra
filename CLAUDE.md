# umbra

## Agent skills

### Issue tracker

Issues and specs live in GitHub Issues for `sergioffpc/umbra` (via the `gh` CLI). See `docs/agents/issue-tracker.md`.

When taking an issue, assign it to yourself first. After its PR is merged: close the issue, unblock the issues it was blocking, and delete its worktree plus local and remote branches. See **Issue lifecycle** in `docs/agents/issue-tracker.md`.

### Triage labels

Default five-role vocabulary: `needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, `wontfix`. See `docs/agents/triage-labels.md`.

### Domain docs

Single-context: one `GLOSSARY.md` and `docs/adr/` at the repo root, and the architecture in `docs/architecture.md` (arc42). Read them before exploring. See `docs/agents/domain.md`.

### Architecture review

`/architecture-review` reviews umbra as a whole against its documents and writes `docs/reviews/architecture-review.md`. It is run by hand; its brief is `.claude/skills/architecture-review/SKILL.md`.

## Documents by audience

`README.md` is for users (how to use umbra), `CONTRIBUTING.md` for developers (how to develop it), `docs/architecture.md` for how umbra works and is built. A PR that changes modules, flows, boundaries or deployment updates `docs/architecture.md` in the same PR. See **Pull requests** in `CONTRIBUTING.md`.

## Math

umbra's code names umbra's math types (`umbra::math`: points, vectors, normals and transforms typed by their coordinate space); Imath is the framework underneath, named only in `umbra::math` and the bridges, and the migration to it is in stages. Never write a math function or type that Imath already has; OpenUSD's Gf stays at the Hydra boundary and is converted on read. See **Math** in `CONTRIBUTING.md`, `docs/adr/0019-imath-is-the-math-framework.md` and `docs/adr/0063-points-vectors-and-transforms-carry-their-space.md`.

## Documentation

The C++ code teaches the rendering theory it implements, to a reader who knows modern C++ and is learning computer graphics. Every C++ file opens with a description block after the SPDX header; every named declaration is documented without restating its name; each shared concept has one owner file the others point at; published methods are cited. See **Documentation** in `CONTRIBUTING.md` and `docs/adr/0020-code-teaches-rendering-theory.md`.
