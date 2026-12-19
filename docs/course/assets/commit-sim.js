// Simulation of how the scene reaches the devices of a render node.
//
// It mounts in each <div class="commit-sim"></div>. It shows, step by step,
// three frames of a small scene: the sync of the prims into host copies, the
// ledger, the change set of each frame in progress, and the commit in each
// device, which copies what changed into its own memory. Each step is a fixed,
// hand-written state: the sequence is the lesson, not a running model.
// The page's `lang` chooses the text, and English stands in for a language
// the tables lack.
(function () {
  // The page's language, and its entry of a table of texts, or English.
  const LANG = document.documentElement.lang.split("-")[0];
  const pick = (texts) => texts[LANG] ?? texts.en;
  const TEXT = pick({
    pt: {
      names: { floor: "chão", sphere: "esfera", sun: "sol", cube: "cubo" },
      cpuMemory: "memória do host · NUMA node 0",
      cpuAccel: "BVH do Embree",
      gpuMemory: "memória do GPU",
      gpuAccel: "GAS e IAS do OptiX",
      triangles: "triângulos",
      light: "luz",
      onlyTransform: "só o transform",
      trianglesInMeters: "triângulos, em metros",
      subdivDiced: "subdivision surface dividida em triângulos",
      lightAcescg: "luz, cores em ACEScg",
      newTransform: "transform novo",
      waiting: "à espera",
      syncing: "a fazer sync",
      waitingCommit: "à espera do commit",
      rendering: "a renderizar",
      renderingFrame: (n) => `a renderizar o frame ${n}`,
      announces: (n) => `C anuncia o frame ${n} ⟶ commit`,
      builtFloorSphere: "construída para chão e esfera",
      sphereKept: "BVH da esfera mantida; nível de topo reconstruído",
      cubeBuilt: "BVH do cubo construída; nível de topo reconstruído",
      steps: [
        "A stage está aberta. Nada foi sincronizado e os devices estão vazios.",
        "Hydra faz sync do frame 1: todos os prims estão dirty. Cada prim converte-se numa host copy, nos tipos do umbra.",
        "O committer compara as host copies com o ledger, que está vazio. A change set do frame 1 adiciona tudo, por dense id. O ledger passa a registar o que os devices vão ter.",
        "O coordinator node anuncia o frame 1 e o render node faz commit. Cada device copia a change set para a sua memória e constrói a sua acceleration structure. O último a acabar liberta as host copies.",
        "Enquanto os devices renderizam o frame 1, o delegate faz sync do frame 2. Só a esfera mudou de posição: só ela está dirty, e só ela tem host copy.",
        "O frame 1 acaba e o coordinator node anuncia o frame 2. A change set só traz a esfera atualizada. Cada device mantém a BVH da esfera e reconstrói só o nível de topo.",
        "Sync do frame 3: o sol é removido e entra um cubo. A change set diz removed para o sol e added para o cubo. O ledger dá ao cubo o dense id 2 dos meshes.",
        "Commit do frame 3: cada device larga o que construiu do sol e adiciona o cubo. Depois, renderiza só da sua memória até ao commit seguinte.",
      ],
      previous: "◀ Anterior",
      next: "Seguinte ▶",
      hostHead: "Host do render node · render delegate",
      stage: "Stage, lida por Hydra",
      removed: (n) => `${n} · removido`,
      noHostCopies: "nenhuma: libertadas depois do commit",
      ledger: "Ledger: o que os devices têm",
      empty: "vazio",
      noFrames: "nenhum",
      framesInProgress: "Frames in progress (no máximo 2)",
      readOnlyInCommit: "Os devices só leem as host copies durante o commit.",
      ownCopies: "Cópias próprias",
      noAccel: "nenhuma",
      stepOf: (at, total) => `passo ${at} de ${total}`,
    },
    en: {
      names: { floor: "floor", sphere: "sphere", sun: "sun", cube: "cube" },
      cpuMemory: "host memory · NUMA node 0",
      cpuAccel: "Embree BVH",
      gpuMemory: "GPU memory",
      gpuAccel: "OptiX GAS and IAS",
      triangles: "triangles",
      light: "light",
      onlyTransform: "only the transform",
      trianglesInMeters: "triangles, in meters",
      subdivDiced: "subdivision surface diced into triangles",
      lightAcescg: "light, colors in ACEScg",
      newTransform: "new transform",
      waiting: "waiting",
      syncing: "syncing",
      waitingCommit: "waiting for the commit",
      rendering: "rendering",
      renderingFrame: (n) => `rendering frame ${n}`,
      announces: (n) => `C announces frame ${n} ⟶ commit`,
      builtFloorSphere: "built for floor and sphere",
      sphereKept: "sphere BVH kept; top level rebuilt",
      cubeBuilt: "cube BVH built; top level rebuilt",
      steps: [
        "The stage is open. Nothing is synced yet, and the devices are empty.",
        "Hydra syncs frame 1: every prim is dirty. Each prim becomes a host copy, in umbra's types.",
        "The committer compares the host copies with the ledger, which is empty. The change set of frame 1 adds everything, by dense id. The ledger now records what the devices are about to hold.",
        "The coordinator node announces frame 1 and the render node commits. Each device copies the change set into its own memory and builds its acceleration structure. The last one to finish frees the host copies.",
        "While the devices render frame 1, the delegate syncs frame 2. Only the sphere moved: only it is dirty, and only it has a host copy.",
        "Frame 1 finishes and the coordinator node announces frame 2. The change set carries only the updated sphere. Each device keeps the sphere's BVH and rebuilds only the top level.",
        "Sync of frame 3: the sun is removed and a cube enters. The change set says removed for the sun and added for the cube. The ledger gives the cube mesh dense id 2.",
        "Commit of frame 3: each device drops what it built for the sun and adds the cube. Then it renders only from its own memory until the next commit.",
      ],
      previous: "◀ Previous",
      next: "Next ▶",
      hostHead: "Render node host · render delegate",
      stage: "Stage, read by Hydra",
      removed: (n) => `${n} · removed`,
      noHostCopies: "none: freed after the commit",
      ledger: "Ledger: what the devices hold",
      empty: "empty",
      noFrames: "none",
      framesInProgress: "Frames in progress (at most 2)",
      readOnlyInCommit: "The devices read the host copies only during the commit.",
      ownCopies: "Own copies",
      noAccel: "none",
      stepOf: (at, total) => `step ${at} of ${total}`,
    },
  });
  // The prims' names; the steps match prims by these names.
  const N = TEXT.names;

  const MESH = "mesh", LIGHT = "light";

  // The devices hold the same; only the memory and the acceleration structure differ.
  const DEVICES = [
    { name: "cpu0", memory: TEXT.cpuMemory, accel: TEXT.cpuAccel },
    { name: "gpu0", memory: TEXT.gpuMemory, accel: TEXT.gpuAccel },
  ];

  const LEDGER_F1 = [
    { kind: MESH, id: 0, name: N.floor }, { kind: MESH, id: 1, name: N.sphere }, { kind: LIGHT, id: 0, name: N.sun },
  ];
  const LEDGER_F3 = [
    { kind: MESH, id: 0, name: N.floor }, { kind: MESH, id: 1, name: N.sphere }, { kind: MESH, id: 2, name: N.cube },
  ];
  const CS_F1 = [
    { op: "added", kind: MESH, id: 0, name: N.floor, what: TEXT.triangles },
    { op: "added", kind: MESH, id: 1, name: N.sphere, what: TEXT.triangles },
    { op: "added", kind: LIGHT, id: 0, name: N.sun, what: TEXT.light },
  ];
  const CS_F2 = [{ op: "updated", kind: MESH, id: 1, name: N.sphere, what: TEXT.onlyTransform }];
  const CS_F3 = [
    { op: "removed", kind: LIGHT, id: 0, name: N.sun, what: "" },
    { op: "added", kind: MESH, id: 2, name: N.cube, what: TEXT.triangles },
  ];
  const HELD_F1 = LEDGER_F1;
  const STAGE = [
    { name: N.floor, kind: MESH }, { name: N.sphere, kind: MESH, note: "subdivision surface" }, { name: N.sun, kind: LIGHT },
  ];
  const STAGE_F3 = [
    { name: N.floor, kind: MESH }, { name: N.sphere, kind: MESH, note: "subdivision surface" }, { name: N.cube, kind: MESH },
  ];

  const STEPS = [
    {
      who: "", text: TEXT.steps[0],
      stage: STAGE, dirty: [], host: [], ledger: [], frames: [], held: [], accel: "", status: TEXT.waiting, lit: [],
    },
    {
      who: "Delegate", text: TEXT.steps[1],
      stage: STAGE, dirty: [N.floor, N.sphere, N.sun],
      host: [
        { name: N.floor, what: TEXT.trianglesInMeters },
        { name: N.sphere, what: TEXT.subdivDiced },
        { name: N.sun, what: TEXT.lightAcescg },
      ],
      ledger: [], frames: [{ n: 1, state: TEXT.syncing, cs: [] }], held: [], accel: "", status: TEXT.waiting, lit: ["host"],
    },
    {
      who: "Delegate", text: TEXT.steps[2],
      stage: STAGE, dirty: [],
      host: [
        { name: N.floor, what: TEXT.trianglesInMeters },
        { name: N.sphere, what: TEXT.subdivDiced },
        { name: N.sun, what: TEXT.lightAcescg },
      ],
      ledger: LEDGER_F1, frames: [{ n: 1, state: TEXT.waitingCommit, cs: CS_F1 }], held: [], accel: "", status: TEXT.waiting, lit: ["ledger", "frames"],
    },
    {
      who: "Devices", text: TEXT.steps[3],
      announce: TEXT.announces(1),
      stage: STAGE, dirty: [], host: [], ledger: LEDGER_F1,
      frames: [{ n: 1, state: TEXT.rendering, cs: [] }],
      held: HELD_F1, accel: TEXT.builtFloorSphere, status: TEXT.renderingFrame(1), lit: ["devices", "host"],
    },
    {
      who: "Delegate", text: TEXT.steps[4],
      stage: STAGE, dirty: [N.sphere],
      host: [{ name: N.sphere, what: TEXT.newTransform }],
      ledger: LEDGER_F1,
      frames: [{ n: 1, state: TEXT.rendering, cs: [] }, { n: 2, state: TEXT.waitingCommit, cs: CS_F2 }],
      held: HELD_F1, accel: TEXT.builtFloorSphere, status: TEXT.renderingFrame(1), lit: ["host", "frames"],
    },
    {
      who: "Devices", text: TEXT.steps[5],
      announce: TEXT.announces(2),
      stage: STAGE, dirty: [], host: [], ledger: LEDGER_F1,
      frames: [{ n: 2, state: TEXT.rendering, cs: [] }],
      held: HELD_F1, changed: [N.sphere], accel: TEXT.sphereKept, status: TEXT.renderingFrame(2), lit: ["devices", "host"],
    },
    {
      who: "Delegate", text: TEXT.steps[6],
      stage: STAGE_F3, dirty: [N.cube], removedStage: [N.sun],
      host: [{ name: N.cube, what: TEXT.trianglesInMeters }],
      ledger: LEDGER_F3,
      frames: [{ n: 2, state: TEXT.rendering, cs: [] }, { n: 3, state: TEXT.waitingCommit, cs: CS_F3 }],
      held: HELD_F1, accel: TEXT.sphereKept, status: TEXT.renderingFrame(2), lit: ["host", "ledger", "frames"],
    },
    {
      who: "Devices", text: TEXT.steps[7],
      announce: TEXT.announces(3),
      stage: STAGE_F3, dirty: [], host: [], ledger: LEDGER_F3,
      frames: [{ n: 3, state: TEXT.rendering, cs: [] }],
      held: LEDGER_F3, changed: [N.cube], accel: TEXT.cubeBuilt, status: TEXT.renderingFrame(3), lit: ["devices", "host"],
    },
  ];

  function el(tag, cls, text) {
    const e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined) e.textContent = text;
    return e;
  }

  function box(title, key, lit, ...children) {
    const b = el("div", "ws-buf" + (lit.includes(key) ? " lit" : ""));
    b.append(el("div", "ws-buftitle", title), ...children);
    return b;
  }

  function item(text, cls) {
    return el("span", "cs-item " + (cls || ""), text);
  }

  function list(items, empty) {
    const wrap = el("div", "cs-list");
    if (items.length === 0) wrap.append(el("span", "ws-note", empty));
    items.forEach((i) => wrap.append(i));
    return wrap;
  }

  const OPS = { added: "added", updated: "updated", removed: "removed" };

  function mount(root) {
    let at = 0;
    root.innerHTML = "";
    const controls = el("div", "ws-controls");
    const back = el("button", "", TEXT.previous);
    const next = el("button", "", TEXT.next);
    const counter = el("span", "ws-note");
    controls.append(back, next, counter);
    const caption = el("div", "cs-caption");
    const grid = el("div", "cs-grid");
    root.append(controls, caption, grid);
    back.onclick = () => { if (at > 0) { at--; draw(); } };
    next.onclick = () => { if (at < STEPS.length - 1) { at++; draw(); } };

    function drawHost(s) {
      const col = el("div", "ws-domain ws-r");
      col.append(el("div", "ws-colhead", TEXT.hostHead));
      col.append(box(TEXT.stage, "stage", s.lit,
        list(s.stage.map((p) => item(`${p.name}${p.note ? " · " + p.note : ""}`,
          p.kind + (s.dirty.includes(p.name) ? " dirty" : "")))
          .concat((s.removedStage || []).map((n) => item(TEXT.removed(n), "light gone"))), "")));
      col.append(box("Host copies", "host", s.lit,
        list(s.host.map((h) => item(`${h.name}: ${h.what}`, "copy")), TEXT.noHostCopies)));
      col.append(box(TEXT.ledger, "ledger", s.lit,
        list(s.ledger.map((l) => item(`${l.kind} ${l.id} · ${l.name}`, l.kind)), TEXT.empty)));
      const frames = el("div", "cs-frames");
      if (s.frames.length === 0) frames.append(el("span", "ws-note", TEXT.noFrames));
      s.frames.forEach((f) => {
        const fb = el("div", "cs-frame");
        fb.append(el("div", "ws-sub", `frame ${f.n} · ${f.state}`));
        if (f.cs.length) {
          fb.append(el("div", "ws-note", "change set:"),
            list(f.cs.map((c) => item(`${OPS[c.op]} ${c.kind} ${c.id} · ${c.name}${c.what ? " · " + c.what : ""}`, "op-" + c.op)), ""));
        }
        frames.append(fb);
      });
      col.append(box(TEXT.framesInProgress, "frames", s.lit, frames));
      return col;
    }

    function drawLane(s) {
      const lane = el("div", "cs-lane");
      if (s.announce) lane.append(el("div", "cs-announce", s.announce));
      lane.append(el("div", "ws-note", TEXT.readOnlyInCommit));
      return lane;
    }

    function drawDevices(s) {
      const col = el("div", "cs-devices");
      DEVICES.forEach((d) => {
        const dom = el("div", "ws-domain cs-device");
        dom.append(el("div", "ws-colhead", d.name), el("div", "ws-mem", d.memory),
          el("div", "ws-status", s.status));
        dom.append(box(TEXT.ownCopies, "devices", s.lit,
          list(s.held.map((h) => item(`${h.kind} ${h.id} · ${h.name}`,
            h.kind + ((s.changed || []).includes(h.name) ? " fresh" : ""))), TEXT.empty)));
        dom.append(box(d.accel, "devices", s.lit, el("div", "ws-note", s.accel || TEXT.noAccel)));
        col.append(dom);
      });
      return col;
    }

    function draw() {
      const s = STEPS[at];
      counter.textContent = TEXT.stepOf(at + 1, STEPS.length);
      back.disabled = at === 0;
      next.disabled = at === STEPS.length - 1;
      caption.innerHTML = "";
      if (s.who) caption.append(el("strong", "", s.who + ": "));
      caption.append(document.createTextNode(s.text));
      grid.innerHTML = "";
      grid.append(drawHost(s), drawLane(s), drawDevices(s));
    }

    draw();
  }

  document.querySelectorAll(".commit-sim").forEach(mount);
})();
