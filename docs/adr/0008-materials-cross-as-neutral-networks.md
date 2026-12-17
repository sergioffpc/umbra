# Materials cross into the Scene as neutral networks

Revised by docs/adr/0013-devices-render-from-their-own-memory.md: the host
compiles each material at the commit, once for each kind of device the
render uses. The devices receive the compiled shaders. Revised by
docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md: the render
delegate, `src/delegate`, translates a material's network. The OpenUSD
bridge holds none of umbra's logic.

A USD material reaches the render delegate as an `HdMaterialNetwork2`. The
network holds its nodes, their parameters and the connections between them,
for MaterialX nodedefs or OSL shaders. The render delegate translates it
into a material network of umbra's types. Each node of that network is a
MaterialX nodedef id or an `.oso` shader, with its parameters and its
connections. The network is neutral: it holds no type of OpenUSD, MaterialX
or OSL, and no shader code. The Scene stores it as it is.

umbra does not use `hdMtlx`, OpenUSD's conversion of Hydra networks into
MaterialX documents. `hdMtlx` would bring MaterialX's types into the render
delegate. The translation umbra needs is a direct walk of the network's
nodes.

The renderer compiles shaders, not the bridge or the Scene:

1. A MaterialX bridge generates OSL from a network (MaterialX's GenOsl).
2. The OSL bridge compiles that OSL, with the `.oso` shaders the network
   names.

Compiling shaders is a phase of the renderer, after the scene loads. The
compile is decided and not built:

- there is no MaterialX bridge;
- the OSL bridge compiles no shader;
- the integrator shades every surface with the fallback material's BSDF, in
  the base color it reads from the network (README, "Status").

The fallback material is an 18% gray diffuse. A prim whose material does not
translate uses it. So does a prim without a material, unless its
`displayColor` gives one.

## Consequences

- The Scene stays a description. It can be built and inspected without
  MaterialX or OSL. The renderer decides how to compile what the Scene
  holds.
- MaterialX and OSL each stay in their own bridge, as OpenUSD stays in
  `src/ext/usd` and `src/delegate`.
