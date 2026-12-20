// Interactive map of umbra's modules, in layers.
//
// It mounts in each <div class="module-map"></div>. A click on a module shows
// what it does, which modules it depends on (green) and which it cannot reach
// (red), as `forge lint --only modules` checks.
// Source: docs/architecture.md (Level 1), forge/modules.py,
// src/<group>/<module>/CMakeLists.txt, src/movie/CMakeLists.txt and
// apps/umbra/CMakeLists.txt.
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

  // The modules of each group of src/, without the bridges of base.
  const RENDER_FRONTEND = ["delegate", "subdivision", "ies", "scene", "commit", "session"];
  const DEVICE = ["validation", "memory", "pipeline", "cpu", "gpu"];
  const RENDER_BACKEND = ["sampler", "density", "spectrum", "camera", "pixel", "light", "material", "integrator"];
  const COORDINATOR = ["run", "checkpoint", "directory", "image"];
  const NETWORK = ["protocol", "service", "transport", "discovery"];
  const CONTRACT = ["product", "film", "pass", "metric", "provenance", "prim"];
  const BASE = ["core", "quantity", "diagnostic", "machine", "thread", "math", "colorimetry"];
  const BRIDGES = ["bridge::*"];
  const MOVIE = ["movie"];

  // What a module of each group cannot reach by the order of the groups:
  // every module outside its own group and the groups under it.
  const OUTSIDE = {
    RENDER_FRONTEND: NETWORK.concat(COORDINATOR, MOVIE),
    DEVICE: RENDER_FRONTEND.concat(NETWORK, COORDINATOR, MOVIE),
    RENDER_BACKEND: RENDER_FRONTEND.concat(DEVICE, NETWORK, COORDINATOR, MOVIE),
    COORDINATOR: RENDER_FRONTEND.concat(DEVICE, RENDER_BACKEND, MOVIE),
    NETWORK: RENDER_FRONTEND.concat(DEVICE, RENDER_BACKEND, COORDINATOR, MOVIE),
    CONTRACT: RENDER_FRONTEND.concat(DEVICE, RENDER_BACKEND, COORDINATOR, NETWORK, MOVIE),
    BASE: RENDER_FRONTEND.concat(DEVICE, RENDER_BACKEND, COORDINATOR, NETWORK, CONTRACT, MOVIE),
    MOVIE: RENDER_FRONTEND.concat(DEVICE, RENDER_BACKEND, COORDINATOR, NETWORK, CONTRACT),
  };

  const LAYERS = [
    { name: { pt: "Aplicação", en: "Application" }, mods: ["apps/umbra"] },
    { name: { pt: "render/frontend: do stage, por Hydra, à change set", en: "render/frontend: the stage, through Hydra, into change sets" }, mods: RENDER_FRONTEND },
    { name: { pt: "device: o que um device guarda e corre", en: "device: what a device holds and runs" }, mods: DEVICE },
    { name: { pt: "render/backend: rendering single-source (clang e nvcc)", en: "render/backend: single-source rendering (clang and nvcc)" }, mods: RENDER_BACKEND },
    { name: { pt: "coordinator: uma run, dos passes aos ficheiros", en: "coordinator: a run, from its passes to its files" }, mods: COORDINATOR },
    { name: { pt: "network: o que junta os dois processos", en: "network: what joins the two processes" }, mods: NETWORK },
    { name: { pt: "contract: aquilo em que as partes do umbra concordam", en: "contract: what umbra's parts agree on" }, mods: CONTRACT },
    { name: { pt: "base: debaixo de todos os módulos", en: "base: under every module" }, mods: BASE.concat(BRIDGES) },
    { name: { pt: "movie: para o umbra encode", en: "movie: for umbra encode" }, mods: MOVIE },
  ];

  // What each module does, in the page's language.
  const ROLES = pick({
    pt: {
      "apps/umbra": "A linha de comandos. `umbra render` faz fork do render node e é o coordinator node da sua run; `umbra join` é um render node de um cluster; `umbra encode` faz o filme. Liga a session ao service (node_stage.h), para que nenhum dependa do outro.",
      delegate: "O render delegate de Hydra do umbra, o renderer de um render node. Tem o que o Hydra cria e chama: os prims, as render settings e o render pass de cada product. Os seus prims fazem sync do stage para host copies.",
      subdivision: "O dicing das subdivision surfaces em triângulos, pelo seu tamanho no ecrã, sobre OpenSubdiv. Não inclui OpenUSD.",
      ies: "O formato IES LM-63: faz parse da fotometria e dos dados TILT de um perfil, para tipos seus.",
      scene: "As host copies: o que o stage se torna no host, nos tipos do umbra, em metros e em ACEScg.",
      commit: "O commit das host copies em todos os devices. O committer compara-as com o ledger, constrói a change set, e manda o validation verificá-la.",
      session: "A session de um render node: um stage, o seu render index e os frames in progress. Faz sync de cada frame um à frente dos devices, e renderiza os seus products pelo frame render do pipeline. Nenhum tipo de OpenUSD sai dela.",
      validation: "O change set check: verifica uma change set contra o que os devices têm, antes de qualquer device fazer commit dela.",
      memory: "O que um device guarda entre commits: os seus prims por dense id, e se um update mantém, faz refit ou reconstrói uma acceleration structure. Encontra a câmara do frame.",
      pipeline: "A interface Device que todos os devices implementam, as host threads que correm os devices, e o frame render que os leva por cada frame.",
      cpu: "O CPU device, um por NUMA node: BVHs do Embree na memória do node, batches cortados em tiles pelas threads do oneTBB.",
      gpu: "O GPU device: um loader no umbra e o módulo libumbra-gpu.so, carregado em run time, sobre CUDA e OptiX.",
      sampler: "O sampler de que todos os devices tiram samples: o PMJ02 do OpenQMC, com blue noise. Explica a estimação de Monte Carlo.",
      density: "As densidades com que os samples são tirados, tipadas pela sua medida e pelo seu espaço, e o peso de MIS.",
      spectrum: "A luz pelos seus comprimentos de onda: os quatro de um path, e o espectro de uma cor.",
      camera: "O modelo de câmara de um product e os rays que lança pelos seus pixels.",
      pixel: "O pixel filter, e como um device junta um batch de samples de um pixel ao seu device film.",
      light: "As luzes de que um device tira samples: as suas formas e interseções, que o Embree e o OptiX chamam, e o sampling de um ponto numa luz.",
      material: "O que os devices fazem de uma material network: a sua base color, e a BSDF matte que faz shading com ela.",
      integrator: "O light transport: o que um path calcula em cada wavefront stage. Fica sobre todos os outros módulos do render backend.",
      run: "O coordinator node de uma run. Sem cena e sem devices: lê o RenderSettings por bridge::usd, sem Hydra. Entrega blocks, faz fold dos partial films no product film, e manda o image escrever os ficheiros.",
      checkpoint: "O checkpoint de uma run: o que guarda, o seu ficheiro, e a verificação que recusa um resume cuja run mudou.",
      directory: "O run directory, cujo conteúdo decide se uma run começa, retoma ou é recusada.",
      image: "O que os films de um frame se tornam: o denoise da cor de um product, o seu ficheiro OpenEXR, e o display que mostra os products enquanto renderizam.",
      protocol: "As mensagens que um render node troca com o seu coordinator node (protocol.h), e como cada lado sabe que o outro está lá. O coordinator node também o liga.",
      service: "O serviço que um render node presta a um coordinator node: junta-se, pede blocks, renderiza cada frame anunciado, e envia um partial film a cada T.",
      transport: "O transporte entre um coordinator node e os seus render nodes: uma ligação TCP por render node, mensagens com tamanho e tipo, e o handshake com o cluster token.",
      discovery: "Como o coordinator node e os render nodes de um cluster se encontram por mDNS.",
      product: "O que são um render product e as suas render vars: os frame parameters, os render buffers e o nome do ficheiro. Sem OpenUSD e sem Hydra, por isso os dois processos partilham-no.",
      film: "O film de um render product: o seu layout, o host film que recebe os device films, e o product film em que um coordinator node faz fold dos partial films.",
      pass: "Os sample passes de um product frame: o pass counter, o tamanho do batch, os blocks que um render node pede, e o pass ledger de onde um coordinator node os entrega.",
      metric: "O que uma run mede de si própria: as estatísticas do frame, o seu JSON no relatório, e as hints. Também dá nome aos tipos de device.",
      provenance: "A stage identity: um digest de cada layer do stage e da config do OpenColorIO. Diz se dois processos renderizam o mesmo stage.",
      prim: "A render data e as change sets que um device recebe, como views por prim id. O render frontend, o render backend e os devices concordam nelas.",
      core: "Aquilo com que todos os ficheiros são escritos: erros, as macros de segurança e os asserts, as marcas do código single-source, e a versão do build.",
      quantity: "Números que levam a sua unidade ou o seu papel: quantidades, índices, contagens e frações.",
      diagnostic: "O log e o progresso de cada fase. Reporta a sinks que o apps/umbra instala, e não escreve nada ele próprio.",
      machine: "O que o umbra lê da máquina: topologia de CPU, memória NUMA, os limites do cgroup e os valores de IO.",
      thread: "O que cada thread prepara primeiro: o seu modo de vírgula flutuante, a sua signal stack e o seu nome.",
      math: "Pontos, vetores, direções, normais e transforms tipados pelo seu espaço, sobre Imath. Header-only; só depende do core e do quantity.",
      colorimetry: "Uma cor como três valores, em ACEScg e em CIE XYZ, e o passo de um para o outro. Header-only, single-source.",
      "bridge::*": "Uma bridge fina por biblioteca: usd, embree, cuda, optix, oidn, oiio, ocio, osl, opensubdiv, openvdb, json, mdns, ffmpeg, sodium. Uma bridge só depende de módulos de base. A bridge::embree depende do math, cujos valores tipados converte.",
      movie: "`umbra encode`: os frames de um product num filme HDR10 AV1, por bridge::ffmpeg. Assenta só em base.",
    },
    en: {
      "apps/umbra": "The command line. `umbra render` forks the render node and is the coordinator node of its run; `umbra join` is a render node of a cluster; `umbra encode` makes the movie. It wires session to service (node_stage.h), so neither depends on the other.",
      delegate: "umbra's Hydra render delegate, a render node's renderer. It holds what Hydra creates and calls: the prims, the render settings and each product's render pass. Its prims sync the stage into host copies.",
      subdivision: "The dicing of subdivision surfaces into triangles, by their size on screen, over OpenSubdiv. It includes no OpenUSD.",
      ies: "The IES LM-63 format: it parses a profile's photometry and its TILT data, into types of its own.",
      scene: "The host copies: what the stage becomes on the host, in umbra's types, in meters and in ACEScg.",
      commit: "The commit of the host copies to every device. The committer diffs them against the ledger, builds the change set, and has validation check it.",
      session: "A render node's session: a stage, its render index and the frames in progress. It syncs each frame one ahead of the devices, and renders its products through pipeline's frame render. No OpenUSD type leaves it.",
      validation: "The change set check: it checks a change set against what the devices hold, before any device commits it.",
      memory: "What a device holds between commits: its prims by dense id, and whether an update keeps, refits or rebuilds an acceleration structure. It finds the frame's camera.",
      pipeline: "The Device interface every device implements, the host threads that run the devices, and the frame render that takes them through each frame.",
      cpu: "The CPU device, one per NUMA node: Embree BVHs in the node's memory, batches cut into tiles across the oneTBB threads.",
      gpu: "The GPU device: a loader in umbra and the libumbra-gpu.so module, loaded at run time, over CUDA and OptiX.",
      sampler: "The sampler all devices draw samples from: OpenQMC's PMJ02, with blue noise. It explains Monte Carlo estimation.",
      density: "The densities samples are drawn with, typed by their measure and their space, and the MIS weight.",
      spectrum: "Light by its wavelengths: the four of a path, and the spectrum of a color.",
      camera: "A product's camera model and the rays it casts through its pixels.",
      pixel: "The pixel filter, and how a device adds a batch of a pixel's samples to its device film.",
      light: "The lights a device samples: their shapes and intersections, which Embree and OptiX call, and the sampling of a point on a light.",
      material: "What the devices make of a material network: its base color, and the matte BSDF that shades with it.",
      integrator: "The light transport: what one path computes at each wavefront stage. It stands over every other module of the render backend.",
      run: "The coordinator node of a run. No scene and no devices: it reads the RenderSettings through bridge::usd, without Hydra. It hands out blocks, folds the partial films into the product film, and has image write the files.",
      checkpoint: "A run's checkpoint: what it holds, its file, and the check that refuses a resume whose run changed.",
      directory: "The run directory, whose contents decide whether a run starts, resumes or is refused.",
      image: "What a frame's films become: the denoise of a product's color, its OpenEXR file, and the display that shows the products while they render.",
      protocol: "The messages a render node exchanges with its coordinator node (protocol.h), and how each end knows the other is there. The coordinator node links it too.",
      service: "A render node's service of a coordinator node: it joins, asks for blocks, renders each frame announced, and sends a partial film every T.",
      transport: "The transport between a coordinator node and its render nodes: one TCP connection per render node, messages with a size and a type, and the handshake with the cluster token.",
      discovery: "How the coordinator node and the render nodes of a cluster find each other through mDNS.",
      product: "What a render product and its render vars are: the frame parameters, the render buffers and the file's name. No OpenUSD and no Hydra, so both processes share it.",
      film: "A render product's film: its layout, the host film that takes the device films, and the product film a coordinator node folds partial films into.",
      pass: "The sample passes of a product frame: the pass counter, the batch size, the blocks a render node asks for, and the pass ledger a coordinator node hands them out from.",
      metric: "What a run measures of itself: the frame statistics, their JSON in the report, and the hints. It also names the device kinds.",
      provenance: "The stage identity: a digest of each layer of the stage and of the OpenColorIO config. It says whether two processes render the same stage.",
      prim: "The render data and the change sets a device is handed, as views by prim id. The render frontend, the render backend and the devices agree on them.",
      core: "What every file is written with: errors, the safety macros and the asserts, the marks of single-source code, and the build's version.",
      quantity: "Numbers that carry their unit or their role: quantities, indices, counts and fractions.",
      diagnostic: "The log and the progress of each phase. It reports to sinks that apps/umbra installs, and writes nothing itself.",
      machine: "What umbra reads of the machine: CPU topology, NUMA memory, the cgroup's limits and the IO figures.",
      thread: "What every thread sets up first: its floating-point mode, its signal stack and its name.",
      math: "Points, vectors, directions, normals and transforms typed by their space, over Imath. Header-only; it depends on core and quantity alone.",
      colorimetry: "A color as three values, in ACEScg and in CIE XYZ, and the step from one to the other. Header-only, single-source.",
      "bridge::*": "One thin bridge per library: usd, embree, cuda, optix, oidn, oiio, ocio, osl, opensubdiv, openvdb, json, mdns, ffmpeg, sodium. A bridge depends on modules of base alone. bridge::embree depends on math, whose typed values it converts.",
      movie: "`umbra encode`: a product's frames into an HDR10 AV1 movie, through bridge::ffmpeg. It stands on base alone.",
    },
  });

  // What each module depends on directly, and what it cannot reach. Beyond
  // the order of the groups, some modules reach no bridge: those of the
  // render backend, `film`, `pass`, `prim` and `product` of contract,
  // `validation` and `memory` of device, and those of base but the bridges.
  const MODS = {
    "apps/umbra": {
      deps: ["delegate", "session", "pipeline", "cpu", "gpu", "run", "checkpoint", "directory", "image", "protocol", "service", "transport", "discovery", "product", "pass", "metric", "provenance", "core", "quantity", "diagnostic", "machine", "thread", "bridge::*", "movie"],
      apart: [],
    },
    delegate: { deps: ["subdivision", "ies", "scene", "pipeline", "product", "film", "pass", "metric", "prim", "core", "quantity", "diagnostic", "math", "bridge::*"], apart: OUTSIDE.RENDER_FRONTEND },
    subdivision: { deps: ["scene", "product", "prim", "core", "quantity", "math"], apart: OUTSIDE.RENDER_FRONTEND },
    ies: { deps: ["core", "quantity", "math"], apart: OUTSIDE.RENDER_FRONTEND },
    scene: { deps: ["ies", "product", "metric", "prim", "core", "quantity", "math"], apart: OUTSIDE.RENDER_FRONTEND },
    commit: { deps: ["delegate", "scene", "validation", "camera", "product", "prim", "core", "diagnostic", "math"], apart: OUTSIDE.RENDER_FRONTEND },
    session: { deps: ["delegate", "ies", "scene", "commit", "pipeline", "product", "pass", "metric", "provenance", "prim", "core", "diagnostic", "machine", "bridge::*"], apart: OUTSIDE.RENDER_FRONTEND },
    validation: { deps: ["memory", "prim", "core", "quantity", "diagnostic", "math"], apart: BRIDGES.concat(OUTSIDE.DEVICE) },
    memory: { deps: ["camera", "product", "prim", "core"], apart: BRIDGES.concat(OUTSIDE.DEVICE) },
    pipeline: { deps: ["product", "film", "pass", "metric", "prim", "core", "diagnostic", "machine", "thread"], apart: OUTSIDE.DEVICE },
    cpu: { deps: ["memory", "pipeline", "sampler", "density", "spectrum", "camera", "pixel", "light", "material", "integrator", "product", "film", "pass", "metric", "prim", "core", "diagnostic", "machine", "thread", "math", "colorimetry", "bridge::*"], apart: OUTSIDE.DEVICE },
    gpu: { deps: ["pipeline", "product", "film", "pass", "metric", "prim", "core", "quantity", "diagnostic", "machine"], apart: OUTSIDE.DEVICE },
    sampler: { deps: ["core"], apart: BRIDGES.concat(OUTSIDE.RENDER_BACKEND) },
    density: { deps: ["core", "math"], apart: BRIDGES.concat(OUTSIDE.RENDER_BACKEND) },
    spectrum: { deps: ["density", "core", "quantity", "math", "colorimetry"], apart: BRIDGES.concat(OUTSIDE.RENDER_BACKEND) },
    camera: { deps: ["product", "prim", "core", "quantity", "math"], apart: BRIDGES.concat(OUTSIDE.RENDER_BACKEND) },
    pixel: { deps: ["product", "film", "core", "quantity", "math", "colorimetry"], apart: BRIDGES.concat(OUTSIDE.RENDER_BACKEND) },
    light: { deps: ["density", "spectrum", "prim", "core", "quantity", "math", "colorimetry"], apart: BRIDGES.concat(OUTSIDE.RENDER_BACKEND) },
    material: { deps: ["density", "spectrum", "prim", "core", "quantity", "math", "colorimetry"], apart: BRIDGES.concat(OUTSIDE.RENDER_BACKEND) },
    integrator: { deps: ["sampler", "density", "spectrum", "camera", "pixel", "light", "material", "product", "film", "core", "quantity", "math", "colorimetry"], apart: BRIDGES.concat(OUTSIDE.RENDER_BACKEND) },
    run: { deps: ["checkpoint", "image", "protocol", "transport", "product", "film", "pass", "metric", "provenance", "core", "quantity", "diagnostic", "machine", "thread", "math", "bridge::*"], apart: OUTSIDE.COORDINATOR },
    checkpoint: { deps: ["product", "film", "provenance", "core", "bridge::*"], apart: OUTSIDE.COORDINATOR },
    directory: { deps: ["product", "core"], apart: OUTSIDE.COORDINATOR },
    image: { deps: ["product", "core", "diagnostic", "math", "colorimetry", "bridge::*"], apart: OUTSIDE.COORDINATOR },
    protocol: { deps: ["transport", "product", "film", "metric", "provenance", "core", "quantity", "machine", "math"], apart: OUTSIDE.NETWORK },
    service: { deps: ["protocol", "transport", "film", "pass", "metric", "provenance", "core", "diagnostic", "machine", "thread"], apart: OUTSIDE.NETWORK },
    transport: { deps: ["core", "diagnostic", "bridge::*"], apart: OUTSIDE.NETWORK },
    discovery: { deps: ["core", "diagnostic", "thread", "bridge::*"], apart: OUTSIDE.NETWORK },
    product: { deps: ["prim", "core", "quantity", "math"], apart: BRIDGES.concat(OUTSIDE.CONTRACT) },
    film: { deps: ["product", "core", "math"], apart: BRIDGES.concat(OUTSIDE.CONTRACT) },
    pass: { deps: ["product", "film", "core", "diagnostic", "machine"], apart: BRIDGES.concat(OUTSIDE.CONTRACT) },
    metric: { deps: ["core", "diagnostic", "machine", "bridge::*"], apart: OUTSIDE.CONTRACT },
    provenance: { deps: ["core", "bridge::*"], apart: OUTSIDE.CONTRACT },
    prim: { deps: ["core", "quantity", "math", "colorimetry"], apart: BRIDGES.concat(OUTSIDE.CONTRACT) },
    core: { deps: [], apart: BRIDGES.concat(OUTSIDE.BASE) },
    quantity: { deps: ["core"], apart: BRIDGES.concat(OUTSIDE.BASE) },
    diagnostic: { deps: ["core"], apart: BRIDGES.concat(OUTSIDE.BASE) },
    machine: { deps: ["core", "quantity", "diagnostic"], apart: BRIDGES.concat(OUTSIDE.BASE) },
    thread: { deps: ["core"], apart: BRIDGES.concat(OUTSIDE.BASE) },
    math: { deps: ["core", "quantity"], apart: BRIDGES.concat(OUTSIDE.BASE) },
    colorimetry: { deps: ["core"], apart: BRIDGES.concat(OUTSIDE.BASE) },
    "bridge::*": { deps: ["core", "diagnostic", "math"], apart: OUTSIDE.BASE },
    movie: { deps: ["core", "diagnostic", "math", "bridge::*"], apart: OUTSIDE.MOVIE },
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
