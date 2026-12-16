// Interactive map of umbra's modules, in layers.
//
// It mounts in each <div class="module-map"></div>. A click on a module shows
// what it does, which modules it depends on (green) and which it cannot reach
// (red), as `forge lint --only modules` checks.
// Source: docs/architecture.md (Level 1), forge/modules.py, src/*/CMakeLists.txt.
(function () {
  const RENDERING = ["sampling", "spectrum", "camera", "film", "light", "material", "integrator"];
  const HYDRA = ["delegate"];
  const BACKENDS = ["device/cpu", "device/gpu"];

  const LAYERS = [
    { name: "Application", mods: ["apps/umbra"] },
    { name: "Coordinator side", mods: ["coordinator", "resume", "movie", "discovery"] },
    { name: "Render node side", mods: ["delegate", "remote"] },
    { name: "Shared by both sides", mods: ["render", "cluster"] },
    { name: "Device backends", mods: BACKENDS },
    { name: "Single-source rendering (clang and nvcc)", mods: RENDERING },
    { name: "Device contract", mods: ["device"] },
    { name: "Bridges", mods: ["ext::*"] },
    { name: "Foundation", mods: ["math", "core"] },
  ];

  const MODS = {
    "apps/umbra": {
      role: "The command line. `umbra render` forks the render node and runs the coordinator; `umbra join` is a render node of a cluster; `umbra encode` makes the movie. It wires the delegate to remote (node_stage.h), so neither depends on the other.",
      deps: ["coordinator", "delegate", "remote", "discovery", "resume", "movie", "render", "cluster", "device", "device/cpu", "device/gpu", "ext::*", "core"],
      apart: [],
    },
    coordinator: {
      role: "No scene and no devices: it reads the RenderSettings through OpenUSD, without Hydra. It hands out blocks, folds the partial films into the product film, and has render write the files.",
      deps: ["cluster", "core", "device", "ext::*", "remote", "render", "resume"],
      apart: HYDRA.concat(BACKENDS, RENDERING),
    },
    resume: {
      role: "The run directory and the checkpoint file: it decides whether a run starts, resumes or is refused.",
      deps: ["core", "device", "ext::*", "render"],
      apart: HYDRA,
    },
    movie: {
      role: "`umbra encode`: a product's frames into an HDR10 AV1 movie, through FFmpeg.",
      deps: ["core", "ext::*", "math"],
      apart: [],
    },
    discovery: {
      role: "How the coordinator and the render nodes of a cluster find each other through mDNS.",
      deps: ["core", "ext::*"],
      apart: [],
    },
    delegate: {
      role: "The Hydra render delegate, only in the render node: prim sync into host copies, ledger, change sets, commit to the devices, and each product's render. No OpenUSD type leaves it.",
      deps: ["camera", "core", "device", "ext::*", "math", "render"],
      apart: ["remote"],
    },
    remote: {
      role: "The render node service: it joins the coordinator, asks for blocks and sends partial films every T. It holds the protocol messages (protocol.h).",
      deps: ["cluster", "core", "device", "render"],
      apart: HYDRA,
    },
    render: {
      role: "Shared by the delegate and the coordinator, without OpenUSD: render products and vars, render buffers, denoise, the EXR files, the frame statistics and what a checkpoint holds.",
      deps: ["core", "device", "ext::*", "math"],
      apart: HYDRA.concat(RENDERING),
    },
    cluster: {
      role: "The transport between the coordinator and the render nodes: one TCP connection per render node, messages with a size and a type, and the handshake with the cluster token.",
      deps: ["core", "ext::*"],
      apart: [],
    },
    "device/cpu": {
      role: "The CPU device, one per NUMA node: Embree BVHs in the node's memory, batches cut into tiles across the oneTBB threads.",
      deps: ["camera", "core", "device", "ext::*", "film", "integrator", "light", "material", "math", "sampling", "spectrum"],
      apart: HYDRA,
    },
    "device/gpu": {
      role: "The GPU device: a loader in umbra and the libumbra-gpu.so module, loaded at run time, over CUDA and OptiX.",
      deps: ["core", "device"],
      apart: HYDRA,
    },
    sampling: { role: "The sampler all devices draw samples from, and the densities typed by their measure.", deps: ["core", "math"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    spectrum: { role: "Light by its wavelengths: the four of a path, and the spectrum of a color.", deps: ["core", "device", "math", "sampling"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    camera: { role: "A product's camera model and the rays it casts through its pixels.", deps: ["core", "device", "math"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    film: { role: "The pixel filter, and how a device adds a batch of samples to its device film.", deps: ["core", "device", "math"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    light: { role: "The light shapes that rays hit, which Embree and OptiX call.", deps: ["core", "device", "math", "sampling", "spectrum"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    material: { role: "What the devices make of a material network: currently, the base color.", deps: ["core", "device", "math", "spectrum"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    integrator: { role: "The light transport: what one path computes at each stage. It is a separate learning track.", deps: ["camera", "core", "device", "film", "light", "material", "math", "sampling", "spectrum"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    device: {
      role: "The contract: the Device interface, the views of render data and change sets, the pass counter, the film layout, the HostFilm and the PartialFilms. It knows neither bridges nor rendering modules.",
      deps: ["core", "math"],
      apart: ["ext::*", "delegate"].concat(RENDERING),
    },
    "ext::*": {
      role: "One thin bridge per library: usd, embree, cuda, optix, oidn, oiio, ocio, osl, opensubdiv, openvdb, json, mdns, ffmpeg, sodium. They depend on core; ext::embree also on device and light.",
      deps: ["core", "device", "light"],
      apart: [],
    },
    math: { role: "Points, vectors, normals and transforms typed by their space, over Imath. It depends only on core; every other module can use it.", deps: ["core"], apart: ["ext::*", "device", "render", "delegate"].concat(RENDERING) },
    core: { role: "The foundation: errors, log and progress, quantities with a unit, CPU and NUMA topology, threads, safety macros.", deps: [], apart: ["delegate", "ext::*"] },
  };

  function el(tag, cls, text) {
    const e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined) e.textContent = text;
    return e;
  }

  function mount(root) {
    root.innerHTML = "";
    const board = el("div", "mm-board");
    const panel = el("div", "mm-panel");
    root.append(el("div", "ws-note", "Click a module. Green: it depends on that one. Red: it cannot reach that one, not even through others."), board, panel);
    const buttons = {};

    LAYERS.forEach((layer) => {
      const row = el("div", "mm-layer");
      row.append(el("div", "mm-layername", layer.name));
      const mods = el("div", "mm-mods");
      layer.mods.forEach((m) => {
        const b = el("button", "mm-mod", m);
        b.onclick = () => select(m);
        buttons[m] = b;
        mods.append(b);
      });
      row.append(mods);
      board.append(row);
    });

    function select(name) {
      const m = MODS[name];
      Object.entries(buttons).forEach(([k, b]) => {
        b.className = "mm-mod" + (k === name ? " sel" : m.deps.includes(k) ? " dep" : m.apart.includes(k) ? " apart" : "");
      });
      panel.innerHTML = "";
      panel.append(el("div", "ws-buftitle", name), el("p", "", m.role));
      if (m.deps.length) panel.append(el("div", "mm-line", "Depends on: " + m.deps.join(", ")));
      if (m.apart.length) panel.append(el("div", "mm-line apart", "Cannot reach: " + m.apart.join(", ")));
    }

    panel.append(el("div", "ws-note", "No module selected."));
  }

  document.querySelectorAll(".module-map").forEach(mount);
})();
