// Interactive map of umbra's modules, in layers.
//
// It mounts in each <div class="module-map"></div>. A click on a module shows
// what it does, which modules it depends on (green) and which it cannot reach
// (red), as `forge lint --only modules` checks.
// Source: docs/architecture.md (Level 1), forge/modules.py, src/*/CMakeLists.txt.
// The page's `lang` chooses the text, and English stands in for a language
// the tables lack.
(function () {
  // The page's language, and its entry of a table of texts, or English.
  const LANG = document.documentElement.lang.split("-")[0];
  const pick = (texts) => texts[LANG] ?? texts.en;
  const TEXT = pick({
    pt: {
      help: "Clica num módulo. Verde: depende dele. Vermelho: não o pode alcançar, nem através de outros.",
      dependsOn: "Depende de: ",
      cannotReach: "Não pode alcançar: ",
      noneSelected: "Nenhum módulo escolhido.",
    },
    en: {
      help: "Click a module. Green: it depends on that one. Red: it cannot reach that one, not even through others.",
      dependsOn: "Depends on: ",
      cannotReach: "Cannot reach: ",
      noneSelected: "No module selected.",
    },
  });

  const RENDERING = ["sampling", "spectrum", "camera", "film", "light", "material", "integrator"];
  const HYDRA = ["delegate"];
  const BACKENDS = ["device/cpu", "device/gpu"];

  const LAYERS = [
    { name: { pt: "Aplicação", en: "Application" }, mods: ["apps/umbra"] },
    { name: { pt: "Lado do coordinator node", en: "Coordinator node side" }, mods: ["coordinator", "resume", "movie", "discovery"] },
    { name: { pt: "Lado do render node", en: "Render node side" }, mods: ["delegate", "remote"] },
    { name: { pt: "Partilhados pelos dois lados", en: "Shared by both sides" }, mods: ["render", "cluster"] },
    { name: { pt: "Backends dos devices", en: "Device backends" }, mods: BACKENDS },
    { name: { pt: "Rendering single-source (clang e nvcc)", en: "Single-source rendering (clang and nvcc)" }, mods: RENDERING },
    { name: { pt: "Contrato dos devices", en: "Device contract" }, mods: ["device"] },
    { name: { pt: "Bridges", en: "Bridges" }, mods: ["ext::*"] },
    { name: { pt: "Fundação", en: "Foundation" }, mods: ["math", "core"] },
  ];

  // What each module does, in the page's language.
  const ROLES = pick({
    pt: {
      "apps/umbra": "A linha de comandos. `umbra render` faz fork do render node e corre o coordinator node; `umbra join` é um render node de um cluster; `umbra encode` faz o filme. Liga o delegate ao remote (node_stage.h), para que nenhum dependa do outro.",
      coordinator: "Sem cena e sem devices: lê o RenderSettings por OpenUSD, sem Hydra, entrega blocks, faz fold dos partial films no product film, e manda o render escrever.",
      resume: "O run directory e o ficheiro de checkpoint: decide se uma run começa, retoma ou é recusada.",
      movie: "`umbra encode`: os frames de um product num filme HDR10 AV1, por FFmpeg.",
      discovery: "Como o coordinator node e os render nodes de um cluster se encontram por mDNS.",
      delegate: "O render delegate de Hydra, só no render node: sync dos prims para host copies, ledger, change sets, commit nos devices, e o render de cada product. Nenhum tipo de OpenUSD sai dele.",
      remote: "O serviço do render node: junta-se ao coordinator node, pede blocks, envia partial films a cada T. Tem as mensagens do protocolo (protocol.h).",
      render: "Partilhado pelo delegate e pelo coordinator node, sem OpenUSD: render products e vars, render buffers, denoise, os ficheiros EXR, as estatísticas do frame e o que um checkpoint guarda.",
      cluster: "O transporte entre o coordinator node e os render nodes: uma ligação TCP por render node, mensagens com tamanho e tipo, e o handshake com o cluster token.",
      "device/cpu": "O CPU device, um por NUMA node: BVHs do Embree na memória do node, batches cortados em tiles pelas threads do oneTBB.",
      "device/gpu": "O GPU device: um loader no umbra e o módulo libumbra-gpu.so, carregado em run time, sobre CUDA e OptiX.",
      sampling: "O sampler de que todos os devices tiram samples, e as densidades tipadas pela sua medida.",
      spectrum: "A luz pelos seus comprimentos de onda: os quatro de um path, e o espectro de uma cor.",
      camera: "O modelo de câmara de um product e os rays que lança pelos seus pixels.",
      film: "O pixel filter, e como um device junta um batch de samples ao seu device film.",
      light: "As formas das luzes que os rays encontram, que o Embree e o OptiX chamam.",
      material: "O que os devices fazem de uma material network: hoje, a base color.",
      integrator: "O light transport: o que um path calcula em cada stage. É outra frente de aprendizagem.",
      device: "O contrato: a interface Device, as views de render data e change sets, o pass counter, o film layout, o HostFilm e os PartialFilms. Não conhece bridges nem módulos de rendering.",
      "ext::*": "Uma bridge fina por biblioteca: usd, embree, cuda, optix, oidn, oiio, ocio, osl, opensubdiv, openvdb, json, mdns, ffmpeg, sodium. Dependem do core; o ext::embree também do math.",
      math: "Pontos, vetores, normais e transforms tipados pelo seu espaço, sobre Imath. Só depende do core; todos os outros podem usá-lo.",
      core: "A fundação: erros, log e progresso, quantidades com unidade, topologia de CPU e NUMA, threads, macros de segurança.",
    },
    en: {
      "apps/umbra": "The command line. `umbra render` forks the render node and runs the coordinator node; `umbra join` is a render node of a cluster; `umbra encode` makes the movie. It wires the delegate to remote (node_stage.h), so neither depends on the other.",
      coordinator: "No scene and no devices: it reads the RenderSettings through OpenUSD, without Hydra. It hands out blocks, folds the partial films into the product film, and has render write the files.",
      resume: "The run directory and the checkpoint file: it decides whether a run starts, resumes or is refused.",
      movie: "`umbra encode`: a product's frames into an HDR10 AV1 movie, through FFmpeg.",
      discovery: "How the coordinator node and the render nodes of a cluster find each other through mDNS.",
      delegate: "The Hydra render delegate, only in the render node: prim sync into host copies, ledger, change sets, commit to the devices, and each product's render. No OpenUSD type leaves it.",
      remote: "The render node service: it joins the coordinator node, asks for blocks and sends partial films every T. It holds the protocol messages (protocol.h).",
      render: "Shared by the delegate and the coordinator node, without OpenUSD: render products and vars, render buffers, denoise, the EXR files, the frame statistics and what a checkpoint holds.",
      cluster: "The transport between the coordinator node and the render nodes: one TCP connection per render node, messages with a size and a type, and the handshake with the cluster token.",
      "device/cpu": "The CPU device, one per NUMA node: Embree BVHs in the node's memory, batches cut into tiles across the oneTBB threads.",
      "device/gpu": "The GPU device: a loader in umbra and the libumbra-gpu.so module, loaded at run time, over CUDA and OptiX.",
      sampling: "The sampler all devices draw samples from, and the densities typed by their measure.",
      spectrum: "Light by its wavelengths: the four of a path, and the spectrum of a color.",
      camera: "A product's camera model and the rays it casts through its pixels.",
      film: "The pixel filter, and how a device adds a batch of samples to its device film.",
      light: "The light shapes that rays hit, which Embree and OptiX call.",
      material: "What the devices make of a material network: currently, the base color.",
      integrator: "The light transport: what one path computes at each stage. It is a separate learning track.",
      device: "The contract: the Device interface, the views of render data and change sets, the pass counter, the film layout, the HostFilm and the PartialFilms. It knows neither bridges nor rendering modules.",
      "ext::*": "One thin bridge per library: usd, embree, cuda, optix, oidn, oiio, ocio, osl, opensubdiv, openvdb, json, mdns, ffmpeg, sodium. They depend on core; ext::embree also on math.",
      math: "Points, vectors, normals and transforms typed by their space, over Imath. It depends only on core; every other module can use it.",
      core: "The foundation: errors, log and progress, quantities with a unit, CPU and NUMA topology, threads, safety macros.",
    },
  });

  const MODS = {
    "apps/umbra": {
      deps: ["coordinator", "delegate", "remote", "discovery", "resume", "movie", "render", "cluster", "device", "device/cpu", "device/gpu", "ext::*", "core"],
      apart: [],
    },
    coordinator: {
      deps: ["cluster", "core", "device", "ext::*", "remote", "render", "resume"],
      apart: HYDRA.concat(BACKENDS, RENDERING),
    },
    resume: {
      deps: ["core", "device", "ext::*", "render"],
      apart: HYDRA,
    },
    movie: {
      deps: ["core", "ext::*", "math"],
      apart: [],
    },
    discovery: {
      deps: ["core", "ext::*"],
      apart: [],
    },
    delegate: {
      deps: ["camera", "core", "device", "ext::*", "math", "render"],
      apart: ["remote"],
    },
    remote: {
      deps: ["cluster", "core", "device", "render"],
      apart: HYDRA,
    },
    render: {
      deps: ["core", "device", "ext::*", "math"],
      apart: HYDRA.concat(RENDERING),
    },
    cluster: {
      deps: ["core", "ext::*"],
      apart: [],
    },
    "device/cpu": {
      deps: ["camera", "core", "device", "ext::*", "film", "integrator", "light", "material", "math", "sampling", "spectrum"],
      apart: HYDRA,
    },
    "device/gpu": {
      deps: ["core", "device"],
      apart: HYDRA,
    },
    sampling: { deps: ["core", "math"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    spectrum: { deps: ["core", "device", "math", "sampling"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    camera: { deps: ["core", "device", "math"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    film: { deps: ["core", "device", "math"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    light: { deps: ["core", "device", "math", "sampling", "spectrum"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    material: { deps: ["core", "device", "math", "spectrum"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    integrator: { deps: ["camera", "core", "device", "film", "light", "material", "math", "sampling", "spectrum"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    device: {
      deps: ["core", "math"],
      apart: ["ext::*", "delegate"].concat(RENDERING),
    },
    "ext::*": {
      deps: ["core", "math"],
      apart: [],
    },
    math: { deps: ["core"], apart: ["ext::*", "device", "render", "delegate"].concat(RENDERING) },
    core: { deps: [], apart: ["delegate", "ext::*"] },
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
    root.append(el("div", "ws-note", TEXT.help), board, panel);
    const buttons = {};

    LAYERS.forEach((layer) => {
      const row = el("div", "mm-layer");
      row.append(el("div", "mm-layername", pick(layer.name)));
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
      panel.append(el("div", "ws-buftitle", name), el("p", "", ROLES[name]));
      if (m.deps.length) panel.append(el("div", "mm-line", TEXT.dependsOn + m.deps.join(", ")));
      if (m.apart.length) panel.append(el("div", "mm-line apart", TEXT.cannotReach + m.apart.join(", ")));
    }

    panel.append(el("div", "ws-note", TEXT.noneSelected));
  }

  document.querySelectorAll(".module-map").forEach(mount);
})();
