# Comments and documents are plain, and say what is

This decision revises docs/adr/0020-code-teaches-rendering-theory.md. ADR
0020 says what to document and where. This one says how to write it, for
whom, and in which tense. It covers every comment and every document: C++
comments, Python comments and docstrings, and Markdown.

## Why

The rules of ADR 0020 hold: owner files, the deletion test, citations. But
umbra's prose is hard to read. Its sentences are long and packed:

| Prose | Mean words a sentence | Over 30 words | Over 50 words |
|---|---|---|---|
| Markdown | 23 | 24% | 5% |
| Module READMEs | 30 | 37% | 14% |
| C++ comments | 19 | 16% | 3% |
| Python comments and docstrings | 15 | 8% | 2% |

`python3 -m forge lint --only readability` measured these. Plain-language
guides aim for a mean of 15 to 20 words, with few sentences over 30. The
mean hides the long tail: one C++ sentence in six is over 30 words.

Here is one step of an algorithm, as it was written:

```text
A film: a film ready is let go once its product's films are started and
no film of the product is granted; its header begins it, its chunks fold
into it, and once whole its passes are no more its render node's to hold,
the render node is measured from it, the next film is let go, and the
product frame ends once every pass of it is folded, which an empty block
tells every render node.
```

It is one sentence of about 70 words. It has nine clauses and eight chained
"it" and "its". It is short, but a reader must decode it.

ADR 0020 also named its reader as someone who "knows modern C++ and is
learning computer graphics". That left room to assume what the reader
already knows of graphics, or of umbra's design. Nor did it say which tense
to write in. A comment that tells what the code used to do, or will do,
goes stale and misleads.

## The decision

### The reader

The reader knows modern C++. They know nothing of computer graphics, and
nothing of umbra's design. Comments explain the theory and the design.
They never explain the language.

### The rules

They apply to C++ comments, Python comments and docstrings, and Markdown.

1. **Present tense.** Say what the code is. History lives in git,
   `CHANGELOG.md` and the ADRs. Plans live in issues and `ROADMAP.md`.
   State a limit as a fact: "Volumes are not rendered.", not "not yet".
   Code names no issue numbers.
2. **One idea a sentence.** Aim for 20 words or fewer. Split any sentence
   over 30. Do not chain clauses with semicolons.
3. **Answer first.** The first sentence says what the thing is or does.
4. **Intuition before formula.** Give one plain sentence, then the math,
   then an example with numbers.
5. **Name the subject, in the active voice.** "The coordinator sends the
   block." Not "the block is let go". Repeat the noun rather than chain "it"
   and "its".
6. **Define a term where it is first used.** The owner file defines it in
   full. Other files define it in one sentence and point at the owner.
7. **Shape for sequences and comparisons.** Use numbered steps, tables, and
   ASCII diagrams for state machines.
8. **Concise is not compressed.** Cut filler and repetition. Keep the
   articles, verbs and subjects that make a sentence parse.

Words for state at run time are present tense too. "The render node no
longer holds the pass" says what happens as the program runs. It is not
history.

### The exemptions

- ADRs, `CHANGELOG.md` and `ROADMAP.md` record the past or plan the future.
  Rule 1 does not bind them. Rules 2 to 8 do.
- `third_party/` is out of scope.
- `CODE_OF_CONDUCT.md` is out of scope. It is the Contributor Covenant's
  text.
- `docs/research/` and `docs/reviews/` are out of scope. They are dated
  records that their own skills write.

### How it is checked

- `python3 -m forge lint --only tense` fails on issue numbers in code and on
  a short list of time-bound phrases. It runs in CI.
- `python3 -m forge lint --only readability` reports the length of the
  sentences, by file and by module. It never fails. Review applies the
  30-word limit.
- Review applies the rest. `CONTRIBUTING.md` (Documentation, Writing) states
  the rules in full.

## Considered options

- **Keep ADR 0020's reader.** A reader "learning computer graphics" lets a
  writer skip steps they think the reader knows. Naming a reader who knows
  nothing of graphics makes every step explicit.
- **A reader who also does not know C++.** Explaining `std::expected` or
  move semantics would bloat every file. It would teach nothing about
  rendering, which is what the comments are for.
- **A hard limit on sentence length.** It would breed sentences chopped to
  please a tool, the filler ADR 0020 rejected. A report shows where to
  look, and review judges.
- **Hold the records to the present tense too.** An ADR's context is the
  past that led to it. A changelog is the past. A roadmap is the future.
  Rewriting them into the present would lose what they record.

## Consequences

- A reader learns a concept without decoding the prose that teaches it.
- Some comments grow longer, since short sentences need more of them. Rule
  8 keeps the length in words that carry meaning.
- Prose that states what the code is goes stale only when the code changes,
  and then review sees both in one diff.
- The whole repository is rewritten to these rules, module by module, as
  the sub-issues of map #893 describe.

### Amended: docs/research/ is gone

The research notes of `docs/research/` were removed. `docs/reviews/` is the
one dated record left out of the writing rules' scope.

### Amended: prose is judged by how easily it reads

A word count measures length, not clarity, and writing to it chops sentences.
So prose has no length target, and the readability report is gone. Review asks
whether a newcomer understands each concept on the first read, without the
formula. The reader also knows school mathematics, and no calculus,
probability densities, vectors or coordinate spaces.

Three rules change with it, as `CONTRIBUTING.md` states them:

- rule 2 is **Easy to read**: a sentence is as long as the idea needs;
- rule 4 is **Plain words first, formula last**: every step is written out,
  and the formula comes only when the code computes it;
- rule 7 is **Draw what has a shape**: a concept with a shape gets a small
  drawing in plain text.
