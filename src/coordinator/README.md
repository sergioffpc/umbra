# coordinator

The coordinator of a distributed render
(`docs/adr/0035-only-the-render-node-renders.md`): what orchestrates it, with
no scene, no render index and no device. It reads the render settings through
the USD bridge, `umbra::ext::usd`, without Hydra, hands out the passes of each
product frame to the render nodes of `remote`, folds their partial films into
one product film per product frame, and denoises and writes the products
through `render`. It runs over the connections of `cluster`, and depends on
`core`, `cluster`, `device`, `remote`, `render`, `resume`, `ext::usd`,
`ext::json`, for the report's line, and `ext::oiio`, for the compression its
writes report.

It opens the stage, reads its render settings at every frame and the
layers it used, for their digests, through `ext::usd`'s `Scene`, and closes
it before the run begins, so that it holds no scene while the run renders.
`Scene` keeps OpenUSD's headers inside the bridge, so the coordinator is
built without exceptions and RTTI, as every module but the bridges and the
render delegate is; it must reach no Hydra library, no render delegate and
no device's backend, which `forge lint --only modules` checks.

Public headers (`include/umbra/coordinator/`). Code outside the module
includes only `coordinator.h` and `frame_report.h` (`apps/umbra`); the
others but `products.h` are public so that their tests reach them, since
a test exercises a module's public interface only (**Testing policy** in
`CONTRIBUTING.md`), and each of these parts, the ledger of passes, the
fold of films, the choice of T, the cluster map, is checked apart, where
a run through `Coordinate` could not reach its edges:

- `coordinator.h`: `Coordinate`, the run of a distributed render with the
  render nodes that connect to it at any time, each accepted only when the
  identity of the stage it opened is the coordinator's
  (`render::StageIdentity`), refused otherwise, naming what differs: the
  run, the frames one after another, the blocks of passes from each product
  frame's counter, sized by the render node's rate measured from its partial
  films and its T, the films let go one at a time per product and folded as
  their chunks arrive, the display and the progress lines of the product
  frames, the denoise and the products' files of each frame while the next
  renders; the render nodes lost or that leave, whose passes are handed out
  again, the run waiting for another once it has none with a cluster,
  failing without; the run failing a frame that fits no device of any render
  node in it; the run's checkpoint, written from its own films every
  interval, as it suspends, as it loses its last render node without a
  cluster and as a frame cannot be written, which fails the run at once, a
  suspend that stops every render node, a cancel, and the resume of a run
  from its checkpoint (`RunCheckpoints`, `RunRequest::control`); the figures
  of what it folded, of the render nodes that joined, and of those turned
  away; and each frame's report, once its write has ended and its render
  nodes' figures are in. Its tests, against a render node of the render
  delegate in the same process, are in `tests/coordinator/`.
- `cancel_confirmation.h`: `CancelConfirmation`, the confirmation of a
  run's cancel: a first SIGINT, counted by `RunControl`, starts a cancel
  pending for 5 s of the coordinator's clock, its countdown at the end of
  the progress line, or one log line off a terminal; a second within them
  requests the cancel, and without one it lapses.
- `cluster_map.h`: `ClusterMap`, what each render node and each of its
  devices did over the run, read from the frames' reports and logged once
  the run ends: passes, their percentages of the render's and of the
  render node's, rates and time waiting for work.
- `product_film.h`: `ProductFilm`, the product film: two films of a product,
  reserved at the start of the run for its largest frame, into which each
  partial film folds chunk by chunk, from the current film into the second,
  the two swapping at its end, or, resumed, from its checkpoint's film; a film
  cut short is discarded with the second film, and gives back its passes. It
  grants one render node at a time the right to send a film of the product,
  the others in the order they asked.
- `film_interval.h`: `FilmIntervalOf` and `FilmCosts`, how the
  coordinator chooses each render node's film interval T: each film's cost,
  from its grant to its fold, smoothed per product, and T = N·C/f, the
  shortest that keeps the films of the N render nodes within f = 10% of
  the coordinator's time, from 1 s to 60 s.
- `frame_report.h`: `FrameReport`, a frame of a distributed render once
  it is over: what the coordinator measured of each render node and the
  figures each sent, its products' writes; its summary line, its hints,
  each naming the render node it is about, and its line of the report,
  `render_nodes` holding every render node's raw figures, a lost one's
  only what the coordinator measured.
- `pass_ledger.h`: `PassLedger`, where each pass of a product frame is:
  not yet handed out, held by the render node it was handed to until a
  film of it folds, returned by a render node lost or gone, which the next
  block takes first, or folded; a product frame resumed starts with its
  checkpoint's passes folded.
- `product_progress.h`: `ProductProgress`, the passes of a product frame
  its progress line counts: those folded, plus, per render node, those its
  heartbeats say it finished that no product film holds yet; a lost render
  node's are taken back off.
- `products.h`: `ProductsOf`, the render products of a frame as the
  coordinator writes them: the RenderSettings prim read without Hydra,
  described to the render module, which converts it as it does the render
  delegate's (`include/umbra/render/settings_products.h`), each file then
  resolved against the run's directory and prepared for writing.

Private headers (`src/coordinator/`): `members.h`, `Members`, the render
nodes of a run, joining and accepted: the listener's thread that accepts
their connections, the run each is sent, the check of its join against the
coordinator's identity, the round of the connections, one message of each at
a time, that the coordinator's thread receives by, the heartbeats it sends
each render node from a thread of its own, the silence it loses one for, and
the watchdog that closes a connection whose send makes no progress;
`checkpoints.h`, `Checkpoints`, the run's checkpoints on the coordinator:
the periodic one, written on a thread of its own while the coordinator
answers its render nodes, and the one written at once as the run stops;
`film_display.h`, `FilmDisplay`, a product frame on the display, from its
product film, copied into buffers of the display's own between two folds,
its light converted to ACEScg, since the films swap at every fold;
`product_frame_state.h`, `ProductFrameState`, a product frame on the
coordinator, its ledger of passes and its product film, the frame of the
run's checkpoint taken from them and the resume of a product frame from
one; `frame_run.h`, `FrameRun`, one frame of the run as its
rounds go, each acting on one event among the render nodes, until the frame
ends; `frame_passes.h`, `FramePasses`, the passes of one frame, from the
block that hands each out to the partial film that folds it;
`frame_measures.h`, `FrameMeasures`, what the coordinator measures of each
render node over one frame, from which its blocks are sized and its entry of
the frame's report is made; `frame_write.h`, `FrameWrite`, the conversion
to ACEScg, denoise and write of a frame folded whole, on a thread of its own
while the next frame
renders; `run.h`, `Run`, the run once it is prepared, its frames one after
another, each handed out, written while the next renders, then reported.
`coordinator.cc` holds `Coordinate` and the run's preparation: the stage's
opening and reading, the films' reservation and where the run starts.
`frame_run.cc`, `frame_passes.cc` and `frame_measures.cc` each define the
class of the header of their name.
