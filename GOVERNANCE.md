# Governance

How umbra decides what changes, who decides it, and what each role must
do. What umbra intends to build is in [ROADMAP.md](ROADMAP.md); how to
contribute is in [CONTRIBUTING.md](CONTRIBUTING.md).

## Model

umbra has a single maintainer, who decides. Anyone may propose a change,
report a problem or comment on one, in the open, on GitHub; the maintainer
accepts or declines it and gives the reason on the issue or the pull
request.

umbra's code is written by AI agents, with [Claude](https://claude.ai) (see
the README's *About this project*). An agent works under the maintainer's
direction: it takes an issue the maintainer has made ready for it, and its
pull request merges only once the maintainer has reviewed it, under the
maintainer's DCO sign-off.

## How decisions are made

| Decision | Where it is made | Who makes it |
| --- | --- | --- |
| Whether a reported problem or request is taken on, and by whom | The issue, through its triage labels: `needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, `wontfix` ([docs/agents/triage-labels.md](docs/agents/triage-labels.md)) | The maintainer |
| A choice of architecture: a dependency, a boundary between modules, a format, a protocol, a policy | An ADR in [docs/adr/](docs/adr/), proposed in a pull request and discussed there or on its issue | The maintainer |
| Whether a change merges | Its pull request, once the required CI jobs pass, which the rulesets of `develop` and `main` enforce (see *Pull requests* in [CONTRIBUTING.md](CONTRIBUTING.md#pull-requests)) | The maintainer, the code owner of every path ([.github/CODEOWNERS](.github/CODEOWNERS)) |
| When a version is released, and the move to 1.0.0 | A release branch, per *Versioning and releases* in [docs/maintaining.md](docs/maintaining.md#versioning-and-releases) | The maintainer |
| How a vulnerability is fixed and disclosed | A private GitHub security advisory, per [SECURITY.md](SECURITY.md) | The maintainer, with the reporter |
| What happens on a breach of the Code of Conduct | Privately, per [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md) | The maintainer |
| A change to this governance | A pull request that changes this file | The maintainer |

## Roles

Who holds the maintainer role is listed in [AUTHORS](AUTHORS) and
[.github/CODEOWNERS](.github/CODEOWNERS); today that is Sergio Carvalho
(@sergioffpc). Every other role is open to anyone.

### Maintainer

Holds admin rights to the repository, its container registry
(`ghcr.io/sergioffpc/umbra`) and its OpenSSF Best Practices entry. The
maintainer:

- triages new issues, and answers bug reports and feature requests;
- reviews and merges pull requests, and keeps `develop` and `main`
  passing their required checks;
- records the decisions of architecture as ADRs;
- cuts releases: the release branch, the signed tag, the changelog and the
  signed release image;
- acknowledges a vulnerability report within 7 days, fixes it, publishes
  its advisory and credits its reporter, per [SECURITY.md](SECURITY.md);
- enforces the Code of Conduct;
- keeps the documents current with the code, and this file current with
  how umbra is run;
- keeps the repository's settings, rulesets and secrets, and updates the
  dependencies when the submodules workflow and Dependabot propose it.

### Contributor

Anyone who opens a pull request. A contributor follows
[CONTRIBUTING.md](CONTRIBUTING.md): an issue first for anything beyond a
small fix, git flow branches, signed Conventional Commits signed off under
the [DCO](DCO), tests with major new functionality, and the documents
updated with the code.

### AI agent

An agent, such as Claude Code, that implements an issue labelled
`ready-for-agent` under the maintainer's direction, following the same
rules as a contributor and [CLAUDE.md](CLAUDE.md). It assigns the issue to
itself, works on its own branch and opens a pull request; it never merges.

### Reporter

Anyone who opens an issue, through the issue forms for bugs and feature
requests, or who reports a vulnerability privately, per
[SECURITY.md](SECURITY.md).

## Continuity

umbra has one maintainer, so its bus factor is 1: no one else holds the
rights to merge, release or answer a vulnerability report. The code, its
history, its issues and its documents are public under the Apache-2.0
license, so anyone may fork it and continue it.
