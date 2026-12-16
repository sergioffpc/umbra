// Simulação de como a cena chega aos devices de um render node.
//
// Monta-se em cada <div class="commit-sim"></div>. Mostra, passo a passo,
// três frames de uma cena pequena: o sync dos prims para host copies, o
// ledger, a change set de cada frame in progress, e o commit em cada device,
// que copia o que mudou para a sua memória. Cada passo é um estado fixo,
// escrito à mão: o que ensina é a sequência, não um modelo que corre.
(function () {
  const MESH = "mesh", LIGHT = "light";

  // Os devices guardam o mesmo; só a memória e a acceleration structure mudam.
  const DEVICES = [
    { name: "cpu0", memory: "memória do host · NUMA node 0", accel: "BVH do Embree" },
    { name: "gpu0", memory: "memória do GPU", accel: "GAS e IAS do OptiX" },
  ];

  const LEDGER_F1 = [
    { kind: MESH, id: 0, name: "chão" }, { kind: MESH, id: 1, name: "esfera" }, { kind: LIGHT, id: 0, name: "sol" },
  ];
  const LEDGER_F3 = [
    { kind: MESH, id: 0, name: "chão" }, { kind: MESH, id: 1, name: "esfera" }, { kind: MESH, id: 2, name: "cubo" },
  ];
  const CS_F1 = [
    { op: "added", kind: MESH, id: 0, name: "chão", what: "triângulos" },
    { op: "added", kind: MESH, id: 1, name: "esfera", what: "triângulos" },
    { op: "added", kind: LIGHT, id: 0, name: "sol", what: "luz" },
  ];
  const CS_F2 = [{ op: "updated", kind: MESH, id: 1, name: "esfera", what: "só o transform" }];
  const CS_F3 = [
    { op: "removed", kind: LIGHT, id: 0, name: "sol", what: "" },
    { op: "added", kind: MESH, id: 2, name: "cubo", what: "triângulos" },
  ];
  const HELD_F1 = LEDGER_F1;
  const STAGE = [
    { name: "chão", kind: MESH }, { name: "esfera", kind: MESH, note: "subdivision surface" }, { name: "sol", kind: LIGHT },
  ];
  const STAGE_F3 = [
    { name: "chão", kind: MESH }, { name: "esfera", kind: MESH, note: "subdivision surface" }, { name: "cubo", kind: MESH },
  ];

  const STEPS = [
    {
      who: "", text: "A stage está aberta. Nada foi sincronizado e os devices estão vazios.",
      stage: STAGE, dirty: [], host: [], ledger: [], frames: [], held: [], accel: "", status: "à espera", lit: [],
    },
    {
      who: "Delegate", text: "Hydra faz sync do frame 1: todos os prims estão dirty. Cada prim converte-se numa host copy, nos tipos do umbra.",
      stage: STAGE, dirty: ["chão", "esfera", "sol"],
      host: [
        { name: "chão", what: "triângulos, em metros" },
        { name: "esfera", what: "subdivision surface dividida em triângulos" },
        { name: "sol", what: "luz, cores em ACEScg" },
      ],
      ledger: [], frames: [{ n: 1, state: "a fazer sync", cs: [] }], held: [], accel: "", status: "à espera", lit: ["host"],
    },
    {
      who: "Delegate", text: "O committer compara as host copies com o ledger, que está vazio. A change set do frame 1 adiciona tudo, por dense id. O ledger passa a registar o que os devices vão ter.",
      stage: STAGE, dirty: [],
      host: [
        { name: "chão", what: "triângulos, em metros" },
        { name: "esfera", what: "subdivision surface dividida em triângulos" },
        { name: "sol", what: "luz, cores em ACEScg" },
      ],
      ledger: LEDGER_F1, frames: [{ n: 1, state: "à espera do commit", cs: CS_F1 }], held: [], accel: "", status: "à espera", lit: ["ledger", "frames"],
    },
    {
      who: "Devices", text: "O coordinator anuncia o frame 1 e o render node faz commit. Cada device copia a change set para a sua memória e constrói a sua acceleration structure. O último a acabar liberta as host copies.",
      announce: "C anuncia o frame 1 ⟶ commit",
      stage: STAGE, dirty: [], host: [], ledger: LEDGER_F1,
      frames: [{ n: 1, state: "a renderizar", cs: [] }],
      held: HELD_F1, accel: "construída para chão e esfera", status: "a renderizar o frame 1", lit: ["devices", "host"],
    },
    {
      who: "Delegate", text: "Enquanto os devices renderizam o frame 1, o delegate faz sync do frame 2. Só a esfera mudou de posição: só ela está dirty, e só ela tem host copy.",
      stage: STAGE, dirty: ["esfera"],
      host: [{ name: "esfera", what: "transform novo" }],
      ledger: LEDGER_F1,
      frames: [{ n: 1, state: "a renderizar", cs: [] }, { n: 2, state: "à espera do commit", cs: CS_F2 }],
      held: HELD_F1, accel: "construída para chão e esfera", status: "a renderizar o frame 1", lit: ["host", "frames"],
    },
    {
      who: "Devices", text: "O frame 1 acaba e o coordinator anuncia o frame 2. A change set só traz a esfera atualizada. Cada device mantém a BVH da esfera e reconstrói só o nível de topo.",
      announce: "C anuncia o frame 2 ⟶ commit",
      stage: STAGE, dirty: [], host: [], ledger: LEDGER_F1,
      frames: [{ n: 2, state: "a renderizar", cs: [] }],
      held: HELD_F1, changed: ["esfera"], accel: "BVH da esfera mantida; nível de topo reconstruído", status: "a renderizar o frame 2", lit: ["devices", "host"],
    },
    {
      who: "Delegate", text: "Sync do frame 3: o sol é removido e entra um cubo. A change set diz removed para o sol e added para o cubo. O ledger dá ao cubo o dense id 2 dos meshes.",
      stage: STAGE_F3, dirty: ["cubo"], removedStage: ["sol"],
      host: [{ name: "cubo", what: "triângulos, em metros" }],
      ledger: LEDGER_F3,
      frames: [{ n: 2, state: "a renderizar", cs: [] }, { n: 3, state: "à espera do commit", cs: CS_F3 }],
      held: HELD_F1, accel: "BVH da esfera mantida; nível de topo reconstruído", status: "a renderizar o frame 2", lit: ["host", "ledger", "frames"],
    },
    {
      who: "Devices", text: "Commit do frame 3: cada device larga o que construiu do sol e adiciona o cubo. Depois, renderiza só da sua memória até ao commit seguinte.",
      announce: "C anuncia o frame 3 ⟶ commit",
      stage: STAGE_F3, dirty: [], host: [], ledger: LEDGER_F3,
      frames: [{ n: 3, state: "a renderizar", cs: [] }],
      held: LEDGER_F3, changed: ["cubo"], accel: "BVH do cubo construída; nível de topo reconstruído", status: "a renderizar o frame 3", lit: ["devices", "host"],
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
    const back = el("button", "", "◀ Anterior");
    const next = el("button", "", "Seguinte ▶");
    const counter = el("span", "ws-note");
    controls.append(back, next, counter);
    const caption = el("div", "cs-caption");
    const grid = el("div", "cs-grid");
    root.append(controls, caption, grid);
    back.onclick = () => { if (at > 0) { at--; draw(); } };
    next.onclick = () => { if (at < STEPS.length - 1) { at++; draw(); } };

    function drawHost(s) {
      const col = el("div", "ws-domain ws-r");
      col.append(el("div", "ws-colhead", "Host do render node · render delegate"));
      col.append(box("Stage, lida por Hydra", "stage", s.lit,
        list(s.stage.map((p) => item(`${p.name}${p.note ? " · " + p.note : ""}`,
          p.kind + (s.dirty.includes(p.name) ? " dirty" : "")))
          .concat((s.removedStage || []).map((n) => item(`${n} · removido`, "light gone"))), "")));
      col.append(box("Host copies", "host", s.lit,
        list(s.host.map((h) => item(`${h.name}: ${h.what}`, "copy")), "nenhuma: libertadas depois do commit")));
      col.append(box("Ledger: o que os devices têm", "ledger", s.lit,
        list(s.ledger.map((l) => item(`${l.kind} ${l.id} · ${l.name}`, l.kind)), "vazio")));
      const frames = el("div", "cs-frames");
      if (s.frames.length === 0) frames.append(el("span", "ws-note", "nenhum"));
      s.frames.forEach((f) => {
        const fb = el("div", "cs-frame");
        fb.append(el("div", "ws-sub", `frame ${f.n} · ${f.state}`));
        if (f.cs.length) {
          fb.append(el("div", "ws-note", "change set:"),
            list(f.cs.map((c) => item(`${OPS[c.op]} ${c.kind} ${c.id} · ${c.name}${c.what ? " · " + c.what : ""}`, "op-" + c.op)), ""));
        }
        frames.append(fb);
      });
      col.append(box("Frames in progress (no máximo 2)", "frames", s.lit, frames));
      return col;
    }

    function drawLane(s) {
      const lane = el("div", "cs-lane");
      if (s.announce) lane.append(el("div", "cs-announce", s.announce));
      lane.append(el("div", "ws-note", "Os devices só leem as host copies durante o commit."));
      return lane;
    }

    function drawDevices(s) {
      const col = el("div", "cs-devices");
      DEVICES.forEach((d) => {
        const dom = el("div", "ws-domain cs-device");
        dom.append(el("div", "ws-colhead", d.name), el("div", "ws-mem", d.memory),
          el("div", "ws-status", s.status));
        dom.append(box("Cópias próprias", "devices", s.lit,
          list(s.held.map((h) => item(`${h.kind} ${h.id} · ${h.name}`,
            h.kind + ((s.changed || []).includes(h.name) ? " fresh" : ""))), "vazio")));
        dom.append(box(d.accel, "devices", s.lit, el("div", "ws-note", s.accel || "nenhuma")));
        col.append(dom);
      });
      return col;
    }

    function draw() {
      const s = STEPS[at];
      counter.textContent = `passo ${at + 1} de ${STEPS.length}`;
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
