--- name: architecture-review description: Review umbra's architecture as a
whole and write one report to docs/reviews/architecture-review.md.
disable-model-invocation: true ---

# Architecture review

Review the architecture of umbra as a whole. umbra is a Hydra render delegate
and path tracer in C++23. It renders on several devices at once: the CPU NUMA
nodes or the GPUs of its render nodes. A coordinator node, which has no
devices, reaches the render nodes over TCP, on its own machine or on others.

The only file you write is the report. Do not edit any other file, commit,
open issues or run CI. Your deliverable is one report, described at the end.

A focus or further questions may follow this line; answer them as well as
the questions below.

$ARGUMENTS

## What to read first

Read these before any code:

1. `docs/architecture.md`, the arc42 description of how umbra is built.
2. `GLOSSARY.md`, the domain vocabulary. Use its terms in the report.
3. Every ADR in `docs/adr/`. List the directory and read each file it holds;
   the report names the range you read and any number absent from it.
4. `CONTRIBUTING.md` and `CLAUDE.md`, for the standards the code is held to.

Load the `codebase-design` skill for the design vocabulary: *module*,
*interface*, *seam*, *adapter*, *depth*, *locality*, *leverage*. Use those
words in their design sense throughout.

Then read the code to check what the documents claim:

- `include/umbra/<group>/<module>/` holds the public interfaces.
- `src/<group>/<module>/` holds the implementations.
- The groups and their modules are the directories you find there.

Read deeply where a question needs it. Don't skim every file evenly.

Find the work in flight: the open issues and pull requests
(`gh issue list`, `gh pr list`), the newest ADRs, and the last weeks of
`git log` on `develop`. Question 5 is about it.

## Questions to answer

1. **Module boundaries.** Does each module have one reason to change? Does
   any dependency run the wrong way, against the ADRs that decide them? For
   example: a module of `device` reaching into `render/frontend`; a bridge
   holding umbra's logic; a call to a third-party library that lets an
   exception, an error or an allocation past umbra's rules. Are there
   shallow modules, whose interface is nearly as complex as what they hide?
   Are there concepts split across modules that belong together?
2. **Documents against code.** Where do `docs/architecture.md` or an ADR
   describe something the code no longer does, or the code do something no
   document records? Name ADRs that contradict each other, or that a later
   ADR has silently overtaken.
3. **The render path and concurrency.** Follow one frame from the commit
   through the devices to the merge and the output files, citing the ADR that
   governs each step. Then follow it again with a checkpoint and with remote
   render nodes. Look for these risks:
   - shared state without a single owner;
   - lifetimes that depend on timing;
   - a lock order that could deadlock;
   - places where "a device reads only its own memory" or "no allocation on
     the hot path" is not actually true.
4. **The distributed design.** Does only the render node render, and does the
   coordinator node hold no device and no scene? How does the protocol cope
   with a render node failing, leaving or joining? The protocol has no
   version of its own, and a cluster runs one build of umbra: what does that
   cost? Which of the few formats that outlive a build are hard to reverse?
5. **Growth.** Which current structures will the work in flight, or any
   likely next step, strain? Examples: more device kinds, larger scenes,
   animation, more AOVs.
6. **Simplification.** Name anything that could be removed or merged with no
   loss: abstractions with one user, layers that only forward, or duplicated
   mechanisms.

## Settled decisions, not to be reopened

These are decided. Don't argue against them. Do report where the code fails
to keep them.

- Imath is the math framework. OpenUSD's Gf stays at the Hydra boundary.
- Lights take the artistic controls of UsdLux. umbra is not limited to
  physical light paths.
- No hot-path allocations. glibc malloc is kept.
- Each device is self-sufficient while rendering, with a replica per node.
- Results need to agree only up to float rounding, never bit for bit.
- The code teaches the rendering theory it implements.
- Development and CI run through `python3 -m forge`. Releases are a chiseled
  image.
- Don't compare umbra to other languages or projects as a way of justifying a
  point. Describe the guarantees directly.

## What to report

Write the report to `docs/reviews/architecture-review.md` in English,
replacing the review before it, which git keeps. It opens with the commit and
date reviewed and the documents it was checked against. Use this structure:

1. **Summary.** At most ten lines: the overall health and the three most
   important findings.
2. **Findings**, ordered by impact. For each finding, give:
   - a title;
   - severity: *high* means it will cause bugs or block planned work,
     *medium* means it costs real effort over time, *low* means it is
     hygiene;
   - evidence: `file:line` and the ADR or section of `docs/architecture.md`
     concerned, with a short quote where it helps;
   - why it matters, in concrete terms;
   - the proposed change, and whether it is a one-way or a two-way door.
3. **Documents to update.** List each ADR or section of
   `docs/architecture.md` that is stale or contradicted, with what to change.
   Propose a superseding ADR where a decision has changed.
4. **What is working well.** Keep it short. It says what must not be broken
   by fixing the findings.
5. **Open questions.** List what you could not settle from the code and
   documents alone.

Mark each finding as *verified* or *suspected*. A verified finding is one
where you read the code that shows it. A suspected finding is inferred from a
document or a pattern. A finding that rests on a subagent's account is also
suspected, until you read the code for it. Prefer fewer verified findings to
many speculative ones.

Once your own findings are written, read the review you are replacing
(`git show HEAD:docs/reviews/architecture-review.md`). For each finding that
it also made, say that the finding stands since the review of that commit.
Reading it only now keeps this review's findings your own.

The report is done when:

- every `file:line` it cites has been opened again and shows what the finding
  says;
- the summary is ten lines or fewer;
- every question above is answered by a finding, by "what is working well",
  or by an open question.

Then reply with the summary and the path to the report.
