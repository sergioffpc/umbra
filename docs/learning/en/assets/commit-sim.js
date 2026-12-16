// Simulation of how the scene reaches the devices of a render node.
//
// It mounts in each <div class="commit-sim"></div>. It shows, step by step,
// three frames of a small scene: the sync of the prims into host copies, the
// ledger, the change set of each frame in progress, and the commit in each
// device, which copies what changed into its own memory. Each step is a fixed,
// hand-written state: the sequence is the lesson, not a running model.
(function () {
  const MESH = "mesh", LIGHT = "light";

  // The devices hold the same; only the memory and the acceleration structure differ.
  const DEVICES = [
    { name: "cpu0", memory: "host memory · NUMA node 0", accel: "Embree BVH" },
    { name: "gpu0", memory: "GPU memory", accel: "OptiX GAS and IAS" },
  ];

  const LEDGER_F1 = [
    { kind: MESH, id: 0, name: "floor" }, { kind: MESH, id: 1, name: "sphere" }, { kind: LIGHT, id: 0, name: "sun" },
  ];
  const LEDGER_F3 = [
    { kind: MESH, id: 0, name: "floor" }, { kind: MESH, id: 1, name: "sphere" }, { kind: MESH, id: 2, name: "cube" },
  ];
  const CS_F1 = [
    { op: "added", kind: MESH, id: 0, name: "floor", what: "triangles" },
    { op: "added", kind: MESH, id: 1, name: "sphere", what: "triangles" },
    { op: "added", kind: LIGHT, id: 0, name: "sun", what: "light" },
  ];
  const CS_F2 = [{ op: "updated", kind: MESH, id: 1, name: "sphere", what: "only the transform" }];
  const CS_F3 = [
    { op: "removed", kind: LIGHT, id: 0, name: "sun", what: "" },
    { op: "added", kind: MESH, id: 2, name: "cube", what: "triangles" },
  ];
  const HELD_F1 = LEDGER_F1;
  const STAGE = [
    { name: "floor", kind: MESH }, { name: "sphere", kind: MESH, note: "subdivision surface" }, { name: "sun", kind: LIGHT },
  ];
  const STAGE_F3 = [
    { name: "floor", kind: MESH }, { name: "sphere", kind: MESH, note: "subdivision surface" }, { name: "cube", kind: MESH },
  ];

  const STEPS = [
    {
      who: "", text: "The stage is open. Nothing is synced yet, and the devices are empty.",
      stage: STAGE, dirty: [], host: [], ledger: [], frames: [], held: [], accel: "", status: "waiting", lit: [],
    },
    {
      who: "Delegate", text: "Hydra syncs frame 1: every prim is dirty. Each prim becomes a host copy, in umbra's types.",
      stage: STAGE, dirty: ["floor", "sphere", "sun"],
      host: [
        { name: "floor", what: "triangles, in meters" },
        { name: "sphere", what: "subdivision surface diced into triangles" },
        { name: "sun", what: "light, colors in ACEScg" },
      ],
      ledger: [], frames: [{ n: 1, state: "syncing", cs: [] }], held: [], accel: "", status: "waiting", lit: ["host"],
    },
    {
      who: "Delegate", text: "The committer compares the host copies with the ledger, which is empty. The change set of frame 1 adds everything, by dense id. The ledger now records what the devices are about to hold.",
      stage: STAGE, dirty: [],
      host: [
        { name: "floor", what: "triangles, in meters" },
        { name: "sphere", what: "subdivision surface diced into triangles" },
        { name: "sun", what: "light, colors in ACEScg" },
      ],
      ledger: LEDGER_F1, frames: [{ n: 1, state: "waiting for the commit", cs: CS_F1 }], held: [], accel: "", status: "waiting", lit: ["ledger", "frames"],
    },
    {
      who: "Devices", text: "The coordinator announces frame 1 and the render node commits. Each device copies the change set into its own memory and builds its acceleration structure. The last one to finish frees the host copies.",
      announce: "C announces frame 1 ⟶ commit",
      stage: STAGE, dirty: [], host: [], ledger: LEDGER_F1,
      frames: [{ n: 1, state: "rendering", cs: [] }],
      held: HELD_F1, accel: "built for floor and sphere", status: "rendering frame 1", lit: ["devices", "host"],
    },
    {
      who: "Delegate", text: "While the devices render frame 1, the delegate syncs frame 2. Only the sphere moved: only it is dirty, and only it has a host copy.",
      stage: STAGE, dirty: ["sphere"],
      host: [{ name: "sphere", what: "new transform" }],
      ledger: LEDGER_F1,
      frames: [{ n: 1, state: "rendering", cs: [] }, { n: 2, state: "waiting for the commit", cs: CS_F2 }],
      held: HELD_F1, accel: "built for floor and sphere", status: "rendering frame 1", lit: ["host", "frames"],
    },
    {
      who: "Devices", text: "Frame 1 finishes and the coordinator announces frame 2. The change set carries only the updated sphere. Each device keeps the sphere's BVH and rebuilds only the top level.",
      announce: "C announces frame 2 ⟶ commit",
      stage: STAGE, dirty: [], host: [], ledger: LEDGER_F1,
      frames: [{ n: 2, state: "rendering", cs: [] }],
      held: HELD_F1, changed: ["sphere"], accel: "sphere BVH kept; top level rebuilt", status: "rendering frame 2", lit: ["devices", "host"],
    },
    {
      who: "Delegate", text: "Sync of frame 3: the sun is removed and a cube enters. The change set says removed for the sun and added for the cube. The ledger gives the cube mesh dense id 2.",
      stage: STAGE_F3, dirty: ["cube"], removedStage: ["sun"],
      host: [{ name: "cube", what: "triangles, in meters" }],
      ledger: LEDGER_F3,
      frames: [{ n: 2, state: "rendering", cs: [] }, { n: 3, state: "waiting for the commit", cs: CS_F3 }],
      held: HELD_F1, accel: "sphere BVH kept; top level rebuilt", status: "rendering frame 2", lit: ["host", "ledger", "frames"],
    },
    {
      who: "Devices", text: "Commit of frame 3: each device drops what it built for the sun and adds the cube. Then it renders only from its own memory until the next commit.",
      announce: "C announces frame 3 ⟶ commit",
      stage: STAGE_F3, dirty: [], host: [], ledger: LEDGER_F3,
      frames: [{ n: 3, state: "rendering", cs: [] }],
      held: LEDGER_F3, changed: ["cube"], accel: "cube BVH built; top level rebuilt", status: "rendering frame 3", lit: ["devices", "host"],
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
    const back = el("button", "", "◀ Previous");
    const next = el("button", "", "Next ▶");
    const counter = el("span", "ws-note");
    controls.append(back, next, counter);
    const caption = el("div", "cs-caption");
    const grid = el("div", "cs-grid");
    root.append(controls, caption, grid);
    back.onclick = () => { if (at > 0) { at--; draw(); } };
    next.onclick = () => { if (at < STEPS.length - 1) { at++; draw(); } };

    function drawHost(s) {
      const col = el("div", "ws-domain ws-r");
      col.append(el("div", "ws-colhead", "Render node host · render delegate"));
      col.append(box("Stage, read by Hydra", "stage", s.lit,
        list(s.stage.map((p) => item(`${p.name}${p.note ? " · " + p.note : ""}`,
          p.kind + (s.dirty.includes(p.name) ? " dirty" : "")))
          .concat((s.removedStage || []).map((n) => item(`${n} · removed`, "light gone"))), "")));
      col.append(box("Host copies", "host", s.lit,
        list(s.host.map((h) => item(`${h.name}: ${h.what}`, "copy")), "none: freed after the commit")));
      col.append(box("Ledger: what the devices hold", "ledger", s.lit,
        list(s.ledger.map((l) => item(`${l.kind} ${l.id} · ${l.name}`, l.kind)), "empty")));
      const frames = el("div", "cs-frames");
      if (s.frames.length === 0) frames.append(el("span", "ws-note", "none"));
      s.frames.forEach((f) => {
        const fb = el("div", "cs-frame");
        fb.append(el("div", "ws-sub", `frame ${f.n} · ${f.state}`));
        if (f.cs.length) {
          fb.append(el("div", "ws-note", "change set:"),
            list(f.cs.map((c) => item(`${OPS[c.op]} ${c.kind} ${c.id} · ${c.name}${c.what ? " · " + c.what : ""}`, "op-" + c.op)), ""));
        }
        frames.append(fb);
      });
      col.append(box("Frames in progress (at most 2)", "frames", s.lit, frames));
      return col;
    }

    function drawLane(s) {
      const lane = el("div", "cs-lane");
      if (s.announce) lane.append(el("div", "cs-announce", s.announce));
      lane.append(el("div", "ws-note", "The devices read the host copies only during the commit."));
      return lane;
    }

    function drawDevices(s) {
      const col = el("div", "cs-devices");
      DEVICES.forEach((d) => {
        const dom = el("div", "ws-domain cs-device");
        dom.append(el("div", "ws-colhead", d.name), el("div", "ws-mem", d.memory),
          el("div", "ws-status", s.status));
        dom.append(box("Own copies", "devices", s.lit,
          list(s.held.map((h) => item(`${h.kind} ${h.id} · ${h.name}`,
            h.kind + ((s.changed || []).includes(h.name) ? " fresh" : ""))), "empty")));
        dom.append(box(d.accel, "devices", s.lit, el("div", "ws-note", s.accel || "none")));
        col.append(dom);
      });
      return col;
    }

    function draw() {
      const s = STEPS[at];
      counter.textContent = `step ${at + 1} of ${STEPS.length}`;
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
