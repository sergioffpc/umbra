# Render vars are named as Hydra names them, and hold the channels they need

It is decided and not built. umbra's raw sources are still `color`,
`depth`, `normal` and `albedo`, and a var holds at most four channels.

A UsdRender RenderVar says where its quantity comes from. Its `sourceType`
names the kind of source, and its `sourceName` says which one:

- `raw` names a quantity of the renderer;
- `lpe` names a light path expression;
- `primvar` names a primvar.

Raw source names are the renderer's own. umbra's are `color`, `depth`,
`normal` and `albedo`, and a var holds at most four channels.

The roadmap adds raw quantities and options of vars:

- motion vectors (#599);
- variance (#616);
- Cryptomatte (#574);
- wavelength bands (#615);
- the shadow catcher (#579);
- a camera's spectral response (#596);
- deep pixels (#588).

Each issue proposes names of its own. Several need more than four channels.
Cryptomatte's six pairs are twelve channels, and sixteen bands are sixteen.

## The decision

- **A raw source is named as Hydra names it.** Hydra has AOV tokens for
  some quantities (`HdAovTokens`: `primId`, `instanceId`, `elementId`,
  `cameraDepth`, `Neye`, `Peye`…). Where Hydra has a token, the source name
  is that token. Where it has none, the name is umbra's. umbra's names are
  in lowerCamelCase, as Hydra's are, with no prefix. So a stage written for
  Hydra renderers asks for umbra's quantities as it asks for theirs.
- **A var's options are `umbra:` attributes on its RenderVar prim.**
  Examples are the number of Cryptomatte pairs or of wavelength bands, or
  the spectral response
  (docs/adr/0045-colors-may-be-spectra-and-vars-choose-a-response.md).
  The `umbra:` prefix names attributes only, never a source.
- **A var holds the channels its quantity and options need.** The limit of
  four channels goes. The commit fixes the count, from the source, its
  data type and its options. The film is allocated then
  (docs/adr/0003-no-allocations-on-the-hot-path.md).
- **umbra reports a source it does not know, or an option it does not
  read.** It gives the warning that unsupported vars already give. The var
  is left out.

## Consequences

- umbra's existing raw sources keep their names. `color` and `depth` are
  Hydra's tokens, and `normal` and `albedo` are umbra's own.
- Each issue that adds a var names it by this rule. The issue lists the
  var's options as `umbra:` attributes. The names themselves stay the
  issues' to settle.
- A var of many channels costs a float or a half per channel per pixel. It
  costs that on every device, in the partial films of a cluster and in the
  checkpoint.
- Channels are written in OpenEXR as `<var>.<channel>`, as today. Each
  var's issue gives the channel names.
