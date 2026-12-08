# The coordinator chooses each render node's T

Revised by docs/adr/0057-the-protocol-has-no-version-of-its-own.md: the
protocol has no version, so no field of it needs one.

This decision revises
docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md, under
which T, how often a render node sends a partial film, was the loopback's
or the network's by where the render node connected from, 1 s and 30 s by
default, and `--film-interval=<loopback>,<network>` set both. It revises
docs/adr/0036-frames-render-one-after-another.md, whose tail of a frame,
bounded by about T, is now bounded by each render node's own T, at most
60 s.

## Why

T sets how often a render node sends a partial film, and so the size of
its blocks, which keep it busy about T. A short T keeps the display, the
checkpoint and a frame's tail close behind the render; a long one spends
less on films. A user cannot know a good value: it depends on the link,
the size of the films and the number of render nodes, none of which the
user measures. Where the render node connected from was a guess at the
link, and nothing more: a loopback film of a large product costs the
coordinator as much to fold as a network one, and a fast network as little
as the loopback.

What films cost, and what T must keep in check, is the coordinator's time.
One thread of the coordinator receives every render node's messages and
folds each film's chunks into the product's film, one film at a time per
product (include/umbra/coordinator/film_fold.h). While it does, the other
render nodes' requests and films wait.

## The rule

Each film's cost is measured on the coordinator's clock, from the grant
that lets it go (`kFilmSend`) until it is folded whole: receiving it and
folding it. The time it waits for its grant, behind another film of its
product, does not count, since the coordinator serves others meanwhile.
Each render node's cost on each product is smoothed by an exponential
moving average, the first film setting it, and its cost per T, C, sums its
products' costs, since it sends one film of each every T.

With a budget f = 10% of the coordinator's time and N render nodes in the
run:

    T = N·C / f, clamped to [1 s, 60 s]

the shortest T that keeps the films within the budget. The 60 s maximum
prevails over the budget: beyond it a frame's tail, the display and the
checkpoint fall too far behind the render. A render node of 0.3 s films
among 4 takes 12 s; one of a few milliseconds stays at 1 s.

Every render node starts at 1 s, the T of its first block, and its first
film folded sets its T. T is chosen again as a film changes a render
node's cost, and for every render node as one joins or leaves the run,
which changes N. Nothing depends on where a render node connected from.

## T travels with each block

`kRun` carries no T any more. Each `kBlock` carries the T its size was
computed with, and the render node schedules its films by the T of the
last block it received, 1 s before its first. A T that changes during a
run needs no message of its own: the next block, which the render node
asks for before its devices run out, brings it. A cluster runs one build
(docs/adr/0031-a-cluster-runs-one-build-of-umbra.md), so the field changes
the protocol without a new version.

## Seen, not set

A debug line says each change of a render node's T, with its film cost, N
and the new T. Each frame's figures say, per render node, its mean T over
the frame and its mean film cost (`film_interval_seconds`,
`film_seconds`). When the 60 s maximum prevailed over the budget, the run
ends with the `film-interval` hint
(docs/adr/0025-a-run-ends-with-measured-hints.md), which says whether
receiving the films or folding them took most of their cost. Its remedy
is a render farm for a run of several frames, its frames split across
machines or smaller clusters with `--frames=A..B`, and fewer render nodes
for a run of one frame, as many as keep the films within the budget.

## Considered options

- **Keep `--film-interval`, with better defaults.** A default fits one
  cluster; the user still has no way to know whether it fits theirs.
- **T from the link's bandwidth, probed or measured per byte.** The link
  is one part of a film's cost; folding is the other, and it is the
  coordinator's alone. The time a film takes on the coordinator holds
  both, with nothing to probe.
- **A budget of the network rather than of the coordinator.** Every
  render node has its own link, but they share the coordinator; the
  coordinator is what one more render node's films slow down.
- **Each render node's T from the sum of every render node's costs.** It
  would charge a fast render node for a slow one's films. Charging each
  its own cost N times keeps the rule per render node and the total within
  the budget when the render nodes are alike, as a cluster's are.
- **A message to change T.** A block already goes to each render node more
  often than T changes, and carries what its size was computed from.

## Consequences

- `--film-interval` is gone: `umbra render` refuses it as an unknown
  option, with exit status 2.
- A render node whose films are cheap sends them every second, on the
  loopback and on a fast network alike; one whose films are dear, or of a
  large cluster, sends them less often, up to every minute.
- A large cluster's tail of a frame, display and checkpoint fall further
  behind the render than a small one's, by as much as its films cost.
- A coordinator whose films overrun the budget even at 60 s says so, and
  what to do, at the end of the run.
