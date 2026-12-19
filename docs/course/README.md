
# The learning course

The course onboards a new contributor to umbra's engineering. It teaches where
each part of umbra lives, how it works and why. Every theme it teaches serves
that goal. Open `en/index.html` in a browser.

This file owns the rules every lesson follows.

## Layout

```
docs/course/
├── README.md              these rules
├── assets/                components and the style sheet, shared by every language
├── en/                    the course
│   ├── index.html
│   ├── lessons/0001-<name>.html
│   └── reference/map.html
└── <language>/            a translation, in the same shape
```

## Themes

1. **A theme is one concept** a contributor needs, with an owner in the
   repository: an ADR, or the file that owns its theory. The owner is the
   lesson's primary source.
2. **A lesson takes 20 to 25 minutes.** A theme that does not fit splits into
   two lessons.
3. **Only built themes are taught.** An open issue, or a decision an ADR records
   as not built, waits until it is built.
4. **The source of a set of themes stays out of the lessons.** A set may come
   from a milestone, an area of the code or a request. No lesson names it.
5. **Lessons follow their prerequisites.** A lesson uses only concepts from
   earlier lessons, or defines them itself.
6. **Numbers run on across the course.** A new set continues from the last
   lesson, and never starts again at 1.

## The anatomy of a lesson

Every lesson has these sections, in this order. Only section 5 is optional.

1. **Header.** The crumbs with the link to the other language, the title, which
   names the concept, a one-sentence subtitle, and the goal box. The goal box
   states one skill the reader can check, and the time the lesson takes.
2. **Before you start.** Three recall questions: two on the previous lesson,
   one on an older lesson. They rephrase that lesson, and never repeat its
   exercises.
3. **The central idea.** The answer first, in one or two paragraphs, with the
   intuition before any formula.
4. **The body.** The concept, its formulas and an example with numbers. It
   cites the owner of each claim.
5. **Try it.** An interactive component, when the concept has dynamics a reader
   sees better by moving it: a flow in time, a graph, a distribution, an
   estimator.
6. **Where it lives in the code.** A table from each step to its file.
7. **Exercise.** Four to six multiple-choice questions.
8. **Recall.** One open question, written from memory, with a model answer.
9. **Primary source.** One file of the repository to read next, and how long it
   takes. An outside source for the theory may follow it.
10. **Close.** The link to the lesson's section of the reference, an invitation
    to ask questions, and the links to the previous and next lessons.

## Questions

- **The options give nothing away.** They have the same number of words, and
  nearly the same number of characters. No option stands out by its format.
- **The right option moves.** Its position varies, and never repeats in two
  questions in a row.
- **Every question has a why** of one or two sentences, which names the ADR or
  the file that owns the answer.
- **Questions apply the concept.** A question asks for a sum, the module to
  change, whether code compiles, or what happens. No question is answered by
  copying a sentence of the lesson.

## Writing

- **Lessons follow ADR 0072**
  (`docs/adr/0072-comments-and-documents-are-plain-and-say-what-is.md`): the
  present tense, one idea a sentence, the answer first, the intuition before
  the formula, the active voice.
- **Lessons cite owners.** They link ADRs and files, never issues, and tell no
  history.
- **Links point at `develop`**:
  `https://github.com/sergioffpc/umbra/blob/develop/<path>`.
- **The body holds about 1200 words at most**, sections 3 to 6 together.

## Languages

- **The course is written in English**, in `en/`. Every lesson, the index and
  the reference exist there first.
- **A translation lives in a folder named for its language**, such as `pt/`. It
  holds the same lessons, with the same numbers and the same questions, the
  right option in the same position. It links to the English page from its
  crumbs, and the English page links to it.
- **File names are in the page's language**, with the same number:
  `en/lessons/0004-the-path-tracer.html` and `pt/lessons/0004-o-path-tracer.html`.
- **Glossary terms stay in English** in every language, as `GLOSSARY.md` names
  them: render node, device film, sample pass, path throughput.
- **A change to a lesson changes its translations** in the same commit, and so
  does a change to the index or the reference.

## Components

- **A component lives once**, in `assets/`, and serves every language. It holds
  the text of each language, chooses by the page's `lang`, and falls back to
  English.
- **A lesson reuses a component first.** A new component is generic enough for
  a second lesson to use.
- **Every page links `assets/style.css`**, and every lesson `assets/quiz.js`,
  which drives the questions, the recall and the score.

| Component | What it shows |
|---|---|
| `quiz.js` | Multiple-choice questions, the free recall, and the score |
| `work-sim.js` | A frame's work between the coordinator node and a render node |
| `commit-sim.js` | How a change set reaches each device at a commit |
| `module-map.js` | The modules in layers, and what each may reach |
| `estimator-sim.js` | A path's estimate, cut at a fixed bounce or ended by Russian roulette |
| `hero-sim.js` | A path's four wavelengths, led by the hero |

No check enforces these rules. Review does.
