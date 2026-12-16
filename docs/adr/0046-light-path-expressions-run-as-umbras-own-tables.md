# Light path expressions run as umbra's own tables

It is decided and not built. A render var whose source is an LPE is kept,
and stays 0.

A light path expression (LPE) is a regular expression over the events of a
light path. The events say where the path starts, what each vertex does to
the light, and where the path ends. `C<RD>L` is the light that reaches the
camera after one diffuse reflection of a light: direct diffuse lighting. A
render var that names an LPE (`lpe:...`) holds only the light of the paths
its expression matches. That is how a compositor gets parts of an image as
layers of their own (#97): direct and indirect, diffuse and specular, and
emission.

A deterministic automaton matches an LPE:

1. A path holds the state it is in.
2. At each event, the path moves to the next state.
3. The path adds its light to every var whose expression accepts the state
   it ends in.

OSL ships an implementation, `OSL::Accumulator`. It compiles the
expressions, and holds a path's state. It writes the light of each accepted
path into outputs of its own. It is a C++ class of the CPU, built on OIIO's
`ustring`. An OptiX kernel cannot run it. Its outputs are not umbra's
films, which are running means folded by passes
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).

## The decision

- **The host compiles, at the commit.** OSL's LPE compiler
  (`OSL::AccumAutomata`) compiles the expressions of a render's LPE vars
  into one deterministic automaton. The host walks the automaton through
  its public queries. It writes the automaton out as umbra's own flat
  table:
  - the transition of each state on each event;
  - the vars each state accepts.

  Events and vars are small integers in the table, in place of `ustring`s.
- **The table travels in the change set.** Each device copies the table
  into its own memory, as it copies any render data
  (docs/adr/0013-devices-render-from-their-own-memory.md).
- **The integrator steps the table.** A path holds its automaton state, an
  integer, beside the rest of its state. At each event, the path reads the
  next state from the table. When the path's light is added, the
  integrator adds it to the film of each var the state accepts. The step is
  umbra's code, one source for the CPU and CUDA. It allocates nothing
  (docs/adr/0003-no-allocations-on-the-hot-path.md).
- **`OSL::Accumulator` is not used.**

## Consequences

- Every device, CPU and GPU, renders LPE vars from one compiled table.
- An LPE var is a film channel like any var. It is a running mean, folded
  by passes across devices, render nodes and the checkpoint. Its spectral
  response is the var's own
  (docs/adr/0045-colors-may-be-spectra-and-vars-choose-a-response.md).
- A path carries one more integer. It pays a table read per event. It also
  pays a loop over the accepted vars where its light is added. A render
  with no LPE var has an empty table and skips both.
- umbra depends on the shape of `OSL::AccumAutomata`'s queries, not on its
  runtime. An OSL upgrade that changes the queries changes only the host's
  conversion.
- What umbra's closures report fixes the event alphabet:
  - the event types: camera, reflection, transmission, volume, light,
    emission;
  - the scattering types: diffuse, glossy, singular.
- #97 settles the rest:
  - the custom labels that shaders set;
  - the expressions umbra accepts;
  - the vars umbra builds in besides LPEs.
