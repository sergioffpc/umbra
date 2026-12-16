# Domain Docs

This file says how the engineering skills read this repository's domain documents when they explore the codebase.

## Before exploring, read these

- **`GLOSSARY.md`** at the repo root, or
- **`GLOSSARY-MAP.md`** at the repo root if it exists: it points at one `GLOSSARY.md` per context. Read each one relevant to the topic.
- **`docs/architecture.md`**: how umbra works and is built, in arc42 sections 1 to 8. It holds the modules, the flow of a render, the deployment and the crosscutting concepts. Read the sections that touch the area you work in.
- **`docs/adr/`**: read the ADRs that touch the area you work in. In a multi-context repository, also check `src/<context>/docs/adr/` for the decisions of one context.

If any of these files does not exist, **proceed silently**. Do not flag its absence, and do not suggest creating it upfront. The `/domain-modeling` skill creates these files when a term or a decision is resolved. `/grill-with-docs` and `/improve-codebase-architecture` reach that skill.

## File structure

Single-context repo (most repos):

```
/
├── GLOSSARY.md
├── docs/adr/
│   ├── 0001-event-sourced-orders.md
│   └── 0002-postgres-for-write-model.md
└── src/
```

Multi-context repo (presence of `GLOSSARY-MAP.md` at the root):

```
/
├── GLOSSARY-MAP.md
├── docs/adr/                          ← system-wide decisions
└── src/
    ├── ordering/
    │   ├── GLOSSARY.md
    │   └── docs/adr/                  ← context-specific decisions
    └── billing/
        ├── GLOSSARY.md
        └── docs/adr/
```

## Use the glossary's vocabulary

When your output names a domain concept, use the term that `GLOSSARY.md` defines. Output means an issue title, a refactor proposal, a hypothesis or a test name. Do not drift to the synonyms that the glossary lists under _Avoid:_.

A concept missing from the glossary is a signal. Either you invent language the project does not use, so reconsider it. Or the glossary has a real gap, so note it for `/domain-modeling`.

## Flag ADR conflicts

When your output contradicts an ADR, say so explicitly. Do not override the ADR silently:

> _Contradicts ADR-0007 (event-sourced orders), but worth reopening because…_
