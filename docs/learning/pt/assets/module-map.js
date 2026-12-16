// Mapa interativo dos módulos do umbra, em camadas.
//
// Monta-se em cada <div class="module-map"></div>. Clicar num módulo mostra o
// que faz, de que módulos depende (a verde) e que módulos não pode alcançar
// (a vermelho), como o `forge lint --only modules` verifica.
// Fonte: docs/architecture.md (Level 1), forge/modules.py, src/*/CMakeLists.txt.
(function () {
  const RENDERING = ["sampling", "spectrum", "camera", "film", "light", "material", "integrator"];
  const HYDRA = ["delegate"];
  const BACKENDS = ["device/cpu", "device/gpu"];

  const LAYERS = [
    { name: "Aplicação", mods: ["apps/umbra"] },
    { name: "Lado do coordinator", mods: ["coordinator", "resume", "movie", "discovery"] },
    { name: "Lado do render node", mods: ["delegate", "remote"] },
    { name: "Partilhados pelos dois lados", mods: ["render", "cluster"] },
    { name: "Backends dos devices", mods: BACKENDS },
    { name: "Rendering single-source (clang e nvcc)", mods: RENDERING },
    { name: "Contrato dos devices", mods: ["device"] },
    { name: "Bridges", mods: ["ext::*"] },
    { name: "Fundação", mods: ["math", "core"] },
  ];

  const MODS = {
    "apps/umbra": {
      role: "A linha de comandos. `umbra render` faz fork do render node e corre o coordinator; `umbra join` é um render node de um cluster; `umbra encode` faz o filme. Liga o delegate ao remote (node_stage.h), para que nenhum dependa do outro.",
      deps: ["coordinator", "delegate", "remote", "discovery", "resume", "movie", "render", "cluster", "device", "device/cpu", "device/gpu", "ext::*", "core"],
      apart: [],
    },
    coordinator: {
      role: "Sem cena e sem devices: lê o RenderSettings por OpenUSD, sem Hydra, entrega blocks, faz fold dos partial films no product film, e manda o render escrever.",
      deps: ["cluster", "core", "device", "ext::*", "remote", "render", "resume"],
      apart: HYDRA.concat(BACKENDS, RENDERING),
    },
    resume: {
      role: "O run directory e o ficheiro de checkpoint: decide se uma run começa, retoma ou é recusada.",
      deps: ["core", "device", "ext::*", "render"],
      apart: HYDRA,
    },
    movie: {
      role: "`umbra encode`: os frames de um product num filme HDR10 AV1, por FFmpeg.",
      deps: ["core", "ext::*", "math"],
      apart: [],
    },
    discovery: {
      role: "Como o coordinator e os render nodes de um cluster se encontram por mDNS.",
      deps: ["core", "ext::*"],
      apart: [],
    },
    delegate: {
      role: "O render delegate de Hydra, só no render node: sync dos prims para host copies, ledger, change sets, commit nos devices, e o render de cada product. Nenhum tipo de OpenUSD sai dele.",
      deps: ["camera", "core", "device", "ext::*", "math", "render"],
      apart: ["remote"],
    },
    remote: {
      role: "O serviço do render node: junta-se ao coordinator, pede blocks, envia partial films a cada T. Tem as mensagens do protocolo (protocol.h).",
      deps: ["cluster", "core", "device", "render"],
      apart: HYDRA,
    },
    render: {
      role: "Partilhado pelo delegate e pelo coordinator, sem OpenUSD: render products e vars, render buffers, denoise, os ficheiros EXR, as estatísticas do frame e o que um checkpoint guarda.",
      deps: ["core", "device", "ext::*", "math"],
      apart: HYDRA.concat(RENDERING),
    },
    cluster: {
      role: "O transporte entre o coordinator e os render nodes: uma ligação TCP por render node, mensagens com tamanho e tipo, e o handshake com o cluster token.",
      deps: ["core", "ext::*"],
      apart: [],
    },
    "device/cpu": {
      role: "O CPU device, um por NUMA node: BVHs do Embree na memória do node, batches cortados em tiles pelas threads do oneTBB.",
      deps: ["camera", "core", "device", "ext::*", "film", "integrator", "light", "material", "math", "sampling", "spectrum"],
      apart: HYDRA,
    },
    "device/gpu": {
      role: "O GPU device: um loader no umbra e o módulo libumbra-gpu.so, carregado em run time, sobre CUDA e OptiX.",
      deps: ["core", "device"],
      apart: HYDRA,
    },
    sampling: { role: "O sampler de que todos os devices tiram samples, e as densidades tipadas pela sua medida.", deps: ["core", "math"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    spectrum: { role: "A luz pelos seus comprimentos de onda: os quatro de um path, e o espectro de uma cor.", deps: ["core", "device", "math", "sampling"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    camera: { role: "O modelo de câmara de um product e os rays que lança pelos seus pixels.", deps: ["core", "device", "math"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    film: { role: "O pixel filter, e como um device junta um batch de samples ao seu device film.", deps: ["core", "device", "math"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    light: { role: "As formas das luzes que os rays encontram, que o Embree e o OptiX chamam.", deps: ["core", "device", "math", "sampling", "spectrum"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    material: { role: "O que os devices fazem de uma material network: hoje, a base color.", deps: ["core", "device", "math", "spectrum"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    integrator: { role: "O light transport: o que um path calcula em cada stage. É outra frente de aprendizagem.", deps: ["camera", "core", "device", "film", "light", "material", "math", "sampling", "spectrum"], apart: ["ext::*"].concat(BACKENDS, HYDRA) },
    device: {
      role: "O contrato: a interface Device, as views de render data e change sets, o pass counter, o film layout, o HostFilm e os PartialFilms. Não conhece bridges nem módulos de rendering.",
      deps: ["core", "math"],
      apart: ["ext::*", "delegate"].concat(RENDERING),
    },
    "ext::*": {
      role: "Uma bridge fina por biblioteca: usd, embree, cuda, optix, oidn, oiio, ocio, osl, opensubdiv, openvdb, json, mdns, ffmpeg, sodium. Dependem do core; o ext::embree também de device e light.",
      deps: ["core", "device", "light"],
      apart: [],
    },
    math: { role: "Pontos, vetores, normais e transforms tipados pelo seu espaço, sobre Imath. Só depende do core; todos os outros podem usá-lo.", deps: ["core"], apart: ["ext::*", "device", "render", "delegate"].concat(RENDERING) },
    core: { role: "A fundação: erros, log e progresso, quantidades com unidade, topologia de CPU e NUMA, threads, macros de segurança.", deps: [], apart: ["delegate", "ext::*"] },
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
    root.append(el("div", "ws-note", "Clica num módulo. Verde: depende dele. Vermelho: não o pode alcançar, nem através de outros."), board, panel);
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
      if (m.deps.length) panel.append(el("div", "mm-line", "Depende de: " + m.deps.join(", ")));
      if (m.apart.length) panel.append(el("div", "mm-line apart", "Não pode alcançar: " + m.apart.join(", ")));
    }

    panel.append(el("div", "ws-note", "Nenhum módulo escolhido."));
  }

  document.querySelectorAll(".module-map").forEach(mount);
})();
