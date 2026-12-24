# Prose teaches with pictures first, and is judged by how easily it reads

This decision revises
docs/adr/0072-comments-and-documents-are-plain-and-say-what-is.md. ADR 0072
named a reader who knows C++ and nothing of graphics. It set a target for
sentence length: aim for 20 words or fewer, and split any sentence over 30.
It explained a concept in one plain sentence, then the formula, then an
example with numbers.

This decision changes three things:

- the reader knows school mathematics, and no more;
- a concept is taught with a picture the reader can see in their head, and
  the formula, if any, comes last;
- prose has no length target. It has one goal: it is easy to read.

## Why

### The formula carried the explanation

Under ADR 0072, the plain sentence came first, but the formula did the
teaching. A reader who cannot read an integral learned the name of the idea
and not the idea. Many people learn rendering from pictures: rays as
threads, light as water, sampling as darts thrown at a board. The comments
gave them none.

### The word count measured the wrong thing

A word count measures length, not clarity. A paragraph can keep every
sentence under 20 words and still lose its reader. It may name a term before
it explains it, or skip the step that links two sentences.

Writing to the count also breeds chopped sentences. ADR 0072 named that risk
itself, when it rejected a hard limit on sentence length. Yet the target
worked as one. It was the easiest part of the rules to check, so writers
followed it first. Agents, above all, split sentences to meet the number,
and the prose became a run of short, disconnected statements.

### The reader's mathematics was unsaid

ADR 0072 said what the reader knows of graphics, and nothing of their
mathematics. Comments then assumed integrals, probability densities and
linear algebra, as the papers they cite do.

## The decision

### The reader

The reader knows modern C++ and the mathematics of secondary school:
fractions, averages, percentages, angles, distances and Pythagoras. They do
not know calculus, probability densities, vectors or coordinate spaces.
They know nothing of computer graphics, and nothing of umbra's design.
Comments explain every idea beyond school mathematics before they use it.

### The rules

The Writing rules in `CONTRIBUTING.md` change in four places.

- **Easy to read** replaces "One idea per sentence". A reader who knows
  nothing of graphics understands each paragraph on the first read.
  Sentences are as long as the idea needs, and vary in length. A sentence
  is split when it makes the reader go back, not when it reaches a count.
- **Picture first, formula last** replaces "Intuition before formula". A
  concept is explained in this order:
  1. an analogy the reader can see: a scene from everyday life that
     behaves as the concept does;
  2. the concept in plain words, tied to the analogy and to what the code
     does;
  3. the formula, only when the code computes it, in a block of its own.
     It lets a reader match a line of code to the mathematics. The
     explanation never depends on it;
  4. an example with numbers, when it helps.
- **One picture per concept** is new. Each concept has one canonical
  analogy. Its owner file tells it in full, and `GLOSSARY.md` gives it in
  one line. Other files reuse the same picture, in a sentence, and point at
  the owner. Every file that names the concept then builds the same mental
  model.
- **Small drawings** are encouraged. A concept with a shape in space, in
  time or in a distribution gets a drawing in plain text next to its
  analogy. The drawing fits on a screen without scrolling, and never
  replaces the words.

A concept is explained as to someone who has never met it and skips
nothing. Every step is written, even one that seems too plain to write. One
new idea comes at a time, and is used before the next one arrives. No text
says "obviously", "simply", "just" or "it is easy to see": what is plain to
the writer is the step the reader is missing.

An analogy is required where a comment explains a concept: a mechanism, an
algorithm or a design decision. A file's description and the owner of a
concept always have one. A comment that only says what a member holds or
returns stays direct, without an analogy.

The other rules of ADR 0072 stay: the present tense, the answer first, the
active voice, terms defined where they are first used, shape for sequences,
and concise without compression.

### How it is checked

Review judges it, with one question: does a newcomer understand each
concept on the first read, without the formula? No tool reports a score.
`checks/readability.py` and `checks/sentence_limit.py` are removed, and
`python3 -m forge lint --only readability` with them. The tense check and
the comment-only guard stay.

A pull request that rewrites prose lists, in its description, each concept
it explains, with its analogy and its drawing.

### The rewrite

The comments and documents are rewritten to these rules: C++ and Python
comments, the modules' READMEs, `README.md` and its manuals, `GLOSSARY.md`
and `docs/architecture.md`. The ADRs, `CHANGELOG.md` and `ROADMAP.md` are
records, and stay as they are.

`GLOSSARY.md` gains the canonical analogies first, all in one pull request,
so that they are chosen together. The modules follow, one pull request each,
in the order of their dependencies: `base`, `render/backend`, `device`,
`render/frontend`, `contract`, `network`, `coordinator` and the apps.
`docs/architecture.md` comes last, since it summarizes them all.

## Considered options

- **Keep the length target, and call it a guide.** ADR 0072 already called
  it that, and writers still treated it as a rule. A number invites
  counting, whatever its wording.
- **A readability score, such as Flesch–Kincaid.** It weighs sentence and
  word length too, so it has the same fault. It also counts the names of
  graphics concepts as hard words, though the text must use them.
- **Drop the formulas from the comments.** A reader of the code then cannot
  tell why a line divides by π or multiplies by a cosine. Kept last, the
  formula serves that reader, and others stop before it.
- **A reader who also does not know school mathematics.** Explaining an
  average to someone who writes modern C++ is condescending, and it fills
  the comments. The hard part is calculus, probability and coordinate
  spaces.
- **An analogy in every comment.** "Returns the port the server listens
  on" needs none. A picture there costs reading and teaches nothing.
- **Each file picks its own analogy.** A reader then holds several
  pictures of one idea, and cannot join them into one model.

## Consequences

- A reader learns a concept from a picture, and meets the formula as a
  summary of what they already understand.
- Comments grow longer where they teach a concept, and stay short where
  they describe a member.
- `GLOSSARY.md` holds the graphics concepts' pictures as well as umbra's
  terms.
- Review has no number to lean on. It must read the text as a newcomer
  would.
- The limits on code stay: function size, file length and line width.
