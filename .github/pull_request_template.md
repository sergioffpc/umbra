<!--
The PR title must be a Conventional Commit (for example
`feat(core): add wrapping multiply`), because features and bugfixes are
squash-merged into develop with the title as the commit header.
-->

## Summary

<!-- What does this change do, and why? -->

Closes #

## Changes

-

## Testing

<!-- How was this verified inside the devcontainer? -->

## Checklist

- [ ] The branch follows git flow naming (`feature/*`, `bugfix/*`, `release/X.Y.Z`, `hotfix/X.Y.Z`, kebab-case)
- [ ] Every commit is a signed Conventional Commit, signed off under the DCO (`git commit -s`)
- [ ] `python3 -m forge check --all` passes inside the devcontainer
- [ ] Major new functionality comes with tests in the automated suite (Testing policy in `CONTRIBUTING.md`)
- [ ] Every new source file carries the Apache-2.0 SPDX header
- [ ] Every unsafe region and NOLINT is justified (`// SAFETY:` comment, named check with a reason)
- [ ] Breaking changes are marked with `!` or a `BREAKING CHANGE:` footer
- [ ] Every reference image changed (`tests/references/*.exr`) is named here by its path, with why, and the old image, the new one and their difference attached as PNG
- [ ] Documentation is updated where needed:
  - `docs/architecture.md` for modules, flows, boundaries or deployment
  - the README, `apps/umbra/README.md`, `apps/umbra/diagnostics.md` or `apps/penumbra/README.md` for what users see
  - `CONTRIBUTING.md` for how umbra is developed
  - `docs/maintaining.md` for CI, the dependencies and releases
  - the module READMEs
  - the index of `CLAUDE.md` for a new ADR
