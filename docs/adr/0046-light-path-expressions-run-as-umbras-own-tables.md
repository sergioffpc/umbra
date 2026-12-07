# Light path expressions run as umbra's own tables

It is decided and not built: a render var whose source is an LPE is kept,
and stays 0.

A light path expression (LPE) is a regular expression over the events of a
light path: where it starts, what each vertex does to the light, and where
it ends. `C<RD>L` is the light that reaches the camera after one diffuse
reflection of a light: direct diffuse lighting. A render var that names an
LPE (`lpe:...`) holds only the light of the paths its expression matches,
which is how a compositor gets the direct and indirect, diffuse and
specular, and emission of an image as layers of its own (#97).

An LPE is matched by a deterministic automaton. A path holds the state it
is in, moves to the next state at each event, and adds its light to every
var whose expression accepts the state it ends in. OSL ships an
implementation, `OSL::Accumulator`: it compiles the expressions, holds a
path's state, and writes the light of each accepted path into outputs of
its own. It is a C++ class of the CPU, built on OIIO's `ustring`: an OptiX
kernel cannot run it, and its outputs are not umbra's films, which are
running means folded by passes
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).

## The decision

- **The host compiles, at the commit.** OSL's LPE compiler
  (`OSL::AccumAutomata`) compiles the expressions of a render's LPE vars
  into one deterministic automaton. The host walks it through its public
  queries and writes it out as umbra's own flat table: the transition of
  each state on each event, and the vars each state accepts, with events
  and vars as small integers in place of `ustring`s.
- **The table travels in the change set.** Each device copies it into its
  own memory, as it copies any render data
  (docs/adr/0013-devices-render-from-their-own-memory.md).
- **The integrator steps it.** A path holds its automaton state, an
  integer, beside the rest of its state. At each event it reads the next
  state from the table, and when its light is added, it adds it to the
  film of each var the state accepts. The step is umbra's code, one source
  for the CPU and CUDA. It allocates nothing
  (docs/adr/0003-no-allocations-on-the-hot-path.md).
- **`OSL::Accumulator` is not used.**

## Consequences

- Every device renders LPE vars, CPU and GPU, from one compiled table.
- An LPE var is a film channel like any var: a running mean, folded by
  passes across devices, render nodes and the checkpoint. Its spectral
  response is the var's own
  (docs/adr/0045-colors-may-be-spectra-and-vars-choose-a-response.md).
- A path carries one more integer, and pays a table read per event and a
  loop over the accepted vars where its light is added. A render with no
  LPE var has an empty table and skips both.
- umbra depends on the shape of `OSL::AccumAutomata`'s queries, not on its
  runtime: an OSL upgrade that changes them changes only the host's
  conversion.
- The event alphabet is fixed by what umbra's closures report: the event
  types (camera, reflection, transmission, volume, light, emission) and
  the scattering types (diffuse, glossy, singular). Custom labels that
  shaders set, the expressions umbra accepts, and the vars it builds in
  besides LPEs, are #97's to settle.
