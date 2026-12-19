# provenance

The `provenance` module holds the stage identity: what makes two processes
render the same scene. A render node and the coordinator node each read the
stage from their own machine's files. The stage identity says whether they
read the same stage, with the same color configuration.

The module depends on `core` and on two bridges:

- `bridge::oiio`, the OpenImageIO bridge, which gives the SHA-1 of each
  layer and of the configuration's text;
- `bridge::ocio`, the OpenColorIO bridge, which reads the color
  configuration.

A render node of `service` joins a run with its stage identity, and
`protocol` carries the join. `run` compares the identity with the
coordinator node's, and `checkpoint` records it.

Public headers (`include/umbra/contract/provenance/`):

- `stage_identity.h`: what makes two processes render the same scene.
  - The stage identity is a digest of each layer of the stage, and of the
    color configuration.
  - A checkpoint records it. A coordinator node compares it with each render
    node's before it accepts the render node.
  - When two identities differ, it says what differs.

The tests are in `tests/contract/provenance/`.
