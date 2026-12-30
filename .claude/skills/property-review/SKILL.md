---
name: property-review
description: Review one module or path of umbra against the property map (physical correctness, numerical robustness, determinism, sampling efficiency, performance, scalability, memory, concurrency, robustness, security, observability, recovery, legibility, modularity, testability, portability), one property per pass, and write one report to docs/reviews/. Use it whenever someone asks to review, audit or assess a module, a directory or a file of umbra for one or more of these properties, or asks whether some part of umbra is correct, fast, safe, robust or readable, even when they name no property. Not for the bugs of a diff (/code-review), the security of pending changes (/security-review) or the architecture as a whole (/architecture-review).
argument-hint: "<module or path> [property or question ...]"
---

# Property review

Review one part of umbra against the property map: sixteen properties, under
four questions. umbra is a Hydra render delegate and path tracer in C++23.

The only file you write in the checkout is the report. Do not edit any other
file, commit, open issues or run CI. Your deliverable is one report, described
at the end.

The target and the properties follow this line. Further questions may follow
them; answer those as well.

$ARGUMENTS

## The property map

A property is one way in which code is good or bad. Each has a section in one
of four reference files, beside this one:

| Question | Properties | Reference |
| --- | --- | --- |
| 1. Is the image right? | physical correctness, numerical robustness, determinism, sampling efficiency | `references/image.md` |
| 2. Is it fast, and does it grow? | performance, scalability, memory, concurrency | `references/speed.md` |
| 3. Does it survive the real world? | robustness, security, observability, recovery | `references/failure.md` |
| 4. Can it change? | legibility, modularity, testability, portability and parity | `references/change.md` |

The questions are in the order of their weight. A fast render of a wrong image
is worth nothing, so question 1 comes first. Order the findings of equal
severity the same way.

Every section of a reference file has the same six parts:

- **Question**: what the property asks of the code.
- **Applies to**: the modules where the question has a meaning.
- **umbra's standard**: the documents that say what "good" is here.
- **Tools already check**: what a compiler, an analyzer or a validator
  enforces, which is no finding.
- **Look for**: the mistakes that no tool sees.
- **Proof**: the command or the test that shows a finding true.

## The target and the properties

**The target** is one module, one directory or a few files. For a module
`<group>/<module>`, it is `src/<group>/<module>/`,
`include/umbra/<group>/<module>/` and `tests/<group>/<module>/`. When the
request names no target, ask for one. Do not pick one, and do not review a
whole group or all of umbra in one go: sixteen passes over many modules read
every file thinly, and find little. Offer to review a group module by module
instead, one report each.

**The properties** are those that the request names. The name of a question
stands for its four properties. When the request names none, review every
property whose **Applies to** covers the target. A property that does not
apply still gets its row in the report, with the reason: physical correctness
has no meaning for `network/transport`.

## What to read first

Read these before the target's code:

1. The module's `README.md`, which states its single responsibility.
2. The ADRs that `CLAUDE.md` lists for the module under **ADRs by module**.
3. `GLOSSARY.md`, for the terms that the code and the report use.
4. For each property, its section of the reference file, and then the
   documents that its **umbra's standard** names.

The standard is umbra's own, never a textbook's. Two examples show why this
matters. A textbook asks that two renders be the same bit for bit; umbra
decides that they agree up to the rounding of floats. A textbook counts a copy
of the scene per device as waste; umbra decides that each device renders from
its own memory. A review that reports such a decision as a defect wastes its
reader's time.

## How to review

**One pass per property.** Read the target once for each property, with that
property's **Look for** list in mind and nothing else. A reader who looks for
a data race follows the threads and the locks. A reader who looks for an
unclear name follows the words. One read that looks for everything follows
neither, and returns what any code review returns.

**Subagents.** With four properties or more, and subagents in the session,
give each question of the map to one reviewer of its own, four at most. Hand
it the target, the path of its reference file, the properties to review, the
rules of this section and the form of a finding. It makes one pass per
property, as above. A finding that rests on a subagent's account is
*suspected* until you open the lines yourself.

**What is no finding.**

- What a tool already checks. Each property's **Tools already check** names
  them. The compiler, clang-tidy, the validators of `checks/` and the
  sanitizers fail the build on those mistakes, so the code under review has
  none of them. Look for what they cannot see.
- A decision that an ADR settles. Report where the code fails to keep the
  decision. When the decision itself seems to hurt the property, say so under
  **Open questions**, with the ADR's number.
- A matter of taste. A finding names a failure: an input or a state, and the
  wrong result that follows. "This could be cleaner" names none.

**A finding needs a failure scenario.** Write the steps: this scene, this
message, this order of two threads, and then what goes wrong. A scenario that
you cannot write down is a sign that the finding is false, or that you do not
understand the code yet. Read more, or drop it.

**Prove what can be proven.** Each finding carries one of three marks:

- *measured*: a command ran, and its output shows the finding. The report
  quotes the command and the lines of output that matter.
- *verified*: you read the code that shows it, and the failure scenario
  follows from those lines step by step.
- *suspected*: it is inferred from a pattern, from a document, or from a
  subagent's account. The report gives the exact command or test that would
  settle it.

Run a property's **Proof** commands when the environment has what they need,
such as the devcontainer, a build tree or a GPU, and when they take minutes,
not hours. Narrow them with `--filter`. Otherwise write the command in the
report for the reader to run. Performance, scalability and sampling efficiency
are measured, never read: reading finds candidates, and a candidate without a
number stays *suspected*.

A proof never changes the checkout under review. A proof that needs a change
to the code, such as breaking a line to see whether a test notices, runs in a
git worktree of its own, which you remove afterwards. Where a build of that
worktree costs too much, describe the change and the expected result instead.

**Try to refute each finding.** Once every pass is done, take each finding and
look for what makes it false: the caller that checks the value first, the
contract that excludes the input, the test that covers the path, the ADR that
decides it. Open the cited lines again. Drop a finding that falls. A false
finding costs more than a missed one: the reader stops trusting the rest of
the report.

**Proposed changes keep umbra's rules.** `CONTRIBUTING.md` owns them. Three
are easy to break in a review:

- no code in `src/`, `include/` or `apps/` exists only to support the tests,
  and no coverage number is a gate;
- the fuzz targets are those of umbra's own parsers of bytes from outside,
  and no other is added;
- the benchmarks inform, and no number has a threshold.

## What to report

Write the report to `docs/reviews/property-review-<target>.md`, in English.
`<target>` is the target's path with dashes, such as `device-cpu` for
`src/device/cpu/`. It replaces the review of the same target before it, which
git keeps. It opens with the commit and date reviewed, the target, the
properties asked for, the documents read and the commands run. Use this
structure:

1. **Summary.** At most ten lines: the state of the target, and the three most
   important findings.
2. **The map.** One table with a row for each of the sixteen properties, in
   the map's order:

   | Property | Status | High | Medium | Low | Strongest proof |
   | --- | --- | --- | --- | --- | --- |
   | Physical correctness | reviewed | 0 | 1 | 0 | verified |
   | Determinism | not applicable: the module draws no sample | | | | |
   | Legibility | not asked | | | | |

   The status is *reviewed*, *not applicable* with its reason, or *not asked*.
3. **Findings**, ordered by severity, then by the map's order. For each
   finding, give:
   - a title, and its property;
   - severity: *high* means a wrong image, a crash, a hang, lost work or a
     breach, on an input that a user or a peer can give; *medium* means it
     costs real time, memory or effort in ordinary use; *low* means hygiene;
   - its mark: *measured*, *verified* or *suspected*;
   - evidence: `file:line`, and the ADR or the section of a document
     concerned, with a short quote where it helps;
   - the failure scenario, step by step;
   - the proof: the command run and its output, or the command to run;
   - the proposed change, and what it costs.
4. **What holds.** For each property reviewed, a line or two on what the
   target does right. It says what a fix of the findings must not break. A
   property with no finding has its entry here, with what you checked.
5. **Open questions.** What the code and the documents alone do not settle.

Once your own findings are written, read the review you are replacing, if git
has one (`git show HEAD:docs/reviews/property-review-<target>.md`). For each
finding that it also makes, say that the finding stands since the review of
that commit. Reading it only now keeps this review's findings your own.

The report is done when:

- every `file:line` it cites is opened again and shows what the finding says;
- every *measured* finding quotes its command and its output;
- every property asked for has its row in the map, and a finding, an entry
  under **What holds** or an open question;
- the summary is ten lines or fewer.

Then reply with the summary, the map and the path to the report.
