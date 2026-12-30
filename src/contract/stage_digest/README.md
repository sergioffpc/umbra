# stage_digest

The `stage_digest` module computes the stage identity of the scene that a
process opened. The identity is a digest of each layer that the scene is
combined from, and one of the color configuration. What it is, and why two
processes compare it, is owned by `stage_identity`
(`include/umbra/contract/stage_identity/stage_identity.h`).

The module takes the SHA-1 of each layer's file, or of the layer's text when it has no
file, and the SHA-1 of the text of the OpenColorIO config that the process
loaded.

The module depends on `core`, on `stage_identity`, whose values it fills, and on
two bridges:

- `bridge::oiio`, the OpenImageIO bridge, which gives the SHA-1 of each
  layer and of the configuration's text;
- `bridge::ocio`, the OpenColorIO bridge, which reads the color
  configuration.

The computation is apart from the values so that the modules that only carry
or compare an identity link neither library. `protocol` and `service` hold
`stage_identity` alone.

These modules compute an identity:

- `run`, for the coordinator node's stage;
- `apps/umbra`, for a render node's stage, through its session.

Public headers (`include/umbra/contract/stage_digest/`):

- `stage_digest.h` says how an identity is computed.
  - `IdentityOf` computes the identity of a stage in this process.
  - `DigestLayers` and `ThisColorConfig` compute its two parts.

The tests are in `tests/contract/stage_digest/`.
