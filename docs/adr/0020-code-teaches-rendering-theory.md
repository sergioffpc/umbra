# The code teaches the rendering theory it implements

Revised by docs/adr/0072-comments-and-documents-are-plain-and-say-what-is.md.
The reader knows modern C++ and nothing of computer graphics or of umbra's
design. Every comment and document, Markdown and Python included, is plain,
in short sentences, and in the present tense.

umbra is a didactic renderer as much as a working one. Its reader knows
modern C++ and comes to learn computer graphics. Until this decision, the
code fell short of that reader in three ways:

- It carried Google-style `//` comments that said what a declaration does.
- Some files opened with a sentence or two after the SPDX header, and most
  did not.
- Nothing said where to find the theory behind an algorithm: the camera
  model, the units of light, the pixel filter, subdivision surfaces.

This decision makes the C++ code the place that teaches it.

## The rule

- The C++ in `src/`, `include/`, `apps/`, `tests/` and `benchmarks/`
  explains the rendering theory it implements: the mathematics, the physics
  of light and the algorithms. It never explains the language.
- Every C++ file opens with a description block right after the SPDX
  header. The block says what the file is, the theory, how (in a `.cc`),
  and its sources.
- Each concept shared by several files has one owner file, usually where it
  is implemented. The owner file explains the concept in full. The others
  summarize it and point at the owner by path.
- The header says what and why. The source says how. Neither repeats the
  other.
- Every named declaration outside a function body is documented. Every
  comment passes the deletion test: it says something the name and type do
  not.
- Published methods are cited, with the section or equation used.
- `CONTRIBUTING.md` (Documentation) states the policy in full. Review
  applies it. `forge lint --only descriptions`, run by its CI job, fails
  when a file in scope has no description block. It checks presence only.

## Considered options

- **Doxygen and a generated site.** Its tags (`@param`, `@return`) push
  comments towards restating the signature. A site is a second place to
  read what the code already says. Plain prose next to the code is read
  where it is changed.
- **A separate `docs/theory/`.** The theory would drift from the code it
  explains. A change to the code would not show the theory out of date.
  Beside the code, the theory is reviewed in the same diff.
- **Document the public API only.** The theory is often in the private
  functions: the numerical tricks, the steps of an algorithm. They are what
  a reader learning the subject most needs.
- **Document only the files a change touches.** The code would teach
  unevenly for a long time. The owner of a shared concept might be the
  last file anyone touches. The whole code base is documented at once.
- **A per-declaration check with libclang.** It would breed filler comments
  written to satisfy a tool. A presence check on the file description is
  cheap and cannot be met by filler worth keeping. Quality is review's job.

## Consequences

- A reader learns a concept from one file. Every other file that uses it
  says where that file is.
- Changing an algorithm means changing its explanation in the same diff.
  Review checks both.
- Comments grow longer, in theory files most of all. The deletion test
  keeps that length in what the code does not already say.
- `GLOSSARY.md` stays umbra's domain only. Graphics terms are defined in
  their owner files.
