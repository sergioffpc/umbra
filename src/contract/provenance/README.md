# provenance

The `provenance` module tells whether two processes of umbra opened the same
scene. The coordinator node and each render node read the scene from the files
of their own machine, and those files may differ. If they did, the image would
mix two scenes. So each process computes a stage identity. It holds a digest,
a short text computed from the content, of each layer that the scene is
combined from, and one of the color configuration. Two processes compare their
identities instead of their files.

The module depends on `core` and on two bridges:

- `bridge::oiio`, the OpenImageIO bridge, which gives the SHA-1 of each
  layer and of the configuration's text;
- `bridge::ocio`, the OpenColorIO bridge, which reads the color
  configuration.

These modules use the identity:

- `service` runs a render node, which sends its identity as it joins a run;
- `protocol` holds the message that carries the identity;
- `run` compares the identity with the coordinator node's, and refuses the
  render node when they differ;
- `checkpoint` records the digests of the layers, and not the color
  configuration. A stopped render goes on only when the layers are the same.

Public headers (`include/umbra/contract/provenance/`):

- `stage_identity.h` owns what a stage identity is, what it covers and what it
  does not.
  - `IdentityOf` computes the identity of a stage in this process.
  - `IdentityDifference` says what differs between two identities.

The tests are in `tests/contract/provenance/`.
