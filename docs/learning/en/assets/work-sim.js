// Interactive simulation of one frame between a coordinator and a render node.
//
// It mounts in each <div class="work-sim"></div>. It shows three columns: the
// coordinator and its buffers, the messages between the two, and the render
// node with its queue of blocks, its devices and the partial film. One tick is
// one batch, about 100 ms.
//
// The model simplifies: one frame, one render product, one render node, batches
// of a fixed size per device, and a block the size of what the render node
// renders in T.
(function () {
  const CONFIG = {
    spp: 48,
    T: 3,
    chunks: 4,
    devices: [
      { name: "cpu0", kind: "CPU", rate: 1, memory: "host memory · NUMA node 0", copy: "copy in RAM" },
      { name: "gpu0", kind: "GPU", rate: 3, memory: "GPU memory", copy: "copy GPU → host" },
    ],
  };
  const RATE = CONFIG.devices.reduce((a, d) => a + d.rate, 0);
  const BLOCK = RATE * CONFIG.T;

  function el(tag, cls, text) {
    const e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined) e.textContent = text;
    return e;
  }

  function span(list) {
    if (list.length === 0) return "—";
    const lo = Math.min(...list), hi = Math.max(...list);
    return lo === hi ? `pass ${lo}` : `passes ${lo}–${hi}`;
  }

  function mount(root) {
    let s;
    let timer = null;

    function reset() {
      s = {
        phase: "start", tick: 0, next: 0, folded: 0,
        cells: Array.from({ length: CONFIG.spp }, () => "free"),
        blocks: [], since: 0, sending: null, handedOff: false,
        devices: CONFIG.devices.map((d) => ({ ...d, batch: [], film: [], host: [] })),
        messages: [], cNote: "waiting for the render node", rNote: "opening the scene and creating the devices",
      };
      draw();
    }

    function send(dir, text) {
      s.messages.unshift({ dir, text, fresh: true });
      s.messages = s.messages.slice(0, 9);
    }

    function queued() {
      return s.blocks.reduce((a, b) => a + b.left.length, 0);
    }

    function requestBlock() {
      if (s.next >= CONFIG.spp || queued() > BLOCK / 2) return;
      send("left", "requests a block of passes");
      const passes = [];
      while (passes.length < BLOCK && s.next < CONFIG.spp) {
        s.cells[s.next] = "out";
        passes.push(s.next++);
      }
      s.blocks.push({ all: passes, left: passes.slice() });
      send("right", `block: ${span(passes)}`);
    }

    function renderBatches() {
      s.devices.forEach((d) => {
        d.batch = [];
        while (d.batch.length < d.rate && s.blocks.length) {
          const block = s.blocks[0];
          d.batch.push(block.left.shift());
          if (block.left.length === 0) s.blocks.shift();
        }
        d.film.push(...d.batch);
      });
    }

    // Swap and zero: after its batch, each device hands its device film to
    // its host film and restarts the device film at zero passes.
    function handOff() {
      const filmed = s.devices.reduce((n, d) => n + d.film.length, 0);
      const last = s.next >= CONFIG.spp && queued() === 0;
      if (filmed === 0 || (s.since < CONFIG.T && !last)) return;
      s.devices.forEach((d) => { d.host.push(...d.film); d.film = []; });
      s.handedOff = true;
      s.since = 0;
      s.rNote = "partial film due: each device hands its device film to the host film and restarts at zero";
    }

    // Take: the partial film gathers the host films of every device and
    // empties them; then it goes out in chunks, one per step. While it goes
    // out, the devices keep handing off to their host films, and the next
    // take waits for the send to finish.
    function sendPartial() {
      if (s.sending) {
        s.sending.chunk++;
      } else {
        const taken = s.devices.flatMap((d) => d.host);
        if (taken.length === 0) return;
        s.devices.forEach((d) => { d.host = []; });
        s.sending = { passes: taken.sort((x, y) => x - y), chunk: 1 };
      }
      const { passes, chunk } = s.sending;
      send("left", `partial film (${passes.length} passes): chunk ${chunk} of ${CONFIG.chunks}`);
      s.cNote = `folds chunk ${chunk} of ${CONFIG.chunks} into the second buffer of the product film`;
      if (chunk < CONFIG.chunks) return;
      passes.forEach((p) => { s.cells[p] = "folded"; });
      s.folded += passes.length;
      s.cNote = `last chunk: swaps the buffers; the product film holds ${s.folded} of ${CONFIG.spp} passes`;
      s.done_sending = true;
    }

    function step() {
      s.messages.forEach((m) => { m.fresh = false; });
      s.partialSent = false;
      s.handedOff = false;
      if (s.done_sending) { s.sending = null; s.done_sending = false; }
      s.devices.forEach((d) => { d.batch = []; });
      if (s.phase === "start") {
        send("left", "joins, with the scene identity");
        send("right", "frame 1");
        s.cNote = "accepts the render node and announces the frame";
        s.rNote = "commits the frame to the devices";
        s.phase = "render";
      } else if (s.phase === "render") {
        s.tick++;
        s.since++;
        s.cNote = "waiting for requests and partial films";
        sendPartial();
        requestBlock();
        renderBatches();
        s.rNote = s.sending
          ? "sends the partial film while the devices render"
          : `the devices render one batch each · tick ${s.tick}`;
        handOff();
        if (s.handedOff && s.sending && !s.done_sending) {
          s.rNote = "partial film due, but the previous one is still going out: the device films land in the host films and wait";
        }
        if (s.folded >= CONFIG.spp) {
          s.cNote = `has all ${CONFIG.spp} passes: denoises and writes the image`;
          s.rNote = "no passes left to render";
          s.phase = "written";
        }
      } else if (s.phase === "written") {
        send("right", "end of the run");
        s.cNote = "image written; ends the run";
        s.rNote = "destroys the devices and exits";
        s.phase = "done";
        stop();
      }
      draw();
    }

    function play() {
      if (timer || s.phase === "done") return;
      timer = setInterval(step, Number(speed.value));
      playBtn.textContent = "⏸ Pause";
    }
    function stop() {
      clearInterval(timer);
      timer = null;
      playBtn.textContent = "▶ Run";
    }

    root.innerHTML = "";
    const controls = el("div", "ws-controls");
    const playBtn = el("button", "", "▶ Run");
    const stepBtn = el("button", "", "One step");
    const resetBtn = el("button", "", "Restart");
    const speed = el("select");
    [["1200", "slow"], ["600", "normal"], ["200", "fast"]].forEach(([v, t]) => {
      const o = el("option", "", t); o.value = v; speed.appendChild(o);
    });
    controls.append(playBtn, stepBtn, resetBtn, speed);
    playBtn.onclick = () => (timer ? stop() : play());
    stepBtn.onclick = () => { stop(); step(); };
    resetBtn.onclick = () => { stop(); reset(); };
    speed.onchange = () => { if (timer) { stop(); play(); } };

    const grid = el("div", "ws-grid");
    root.append(controls, grid);

    function box(title, cls, ...children) {
      const b = el("div", "ws-buf " + (cls || ""));
      b.append(el("div", "ws-buftitle", title), ...children);
      return b;
    }

    function cell(pass, cls) {
      const c = el("i", "c " + cls, String(pass));
      c.title = `pass ${pass}`;
      return c;
    }

    function cells(passes, cls, extra) {
      const row = el("div", "ws-cells" + (extra ? " " + extra : ""));
      passes.forEach((p) => row.append(cell(p, typeof cls === "function" ? cls(p) : cls)));
      return row;
    }

    function drawCoordinator() {
      const col = el("div", "ws-domain ws-c");
      col.append(el("div", "ws-colhead", "Coordinator"), el("div", "ws-status", s.cNote));
      const all = Array.from({ length: CONFIG.spp }, (_, i) => i);
      col.append(box(`Passes of the product (${CONFIG.spp} samples per pixel)`, "",
        cells(all, (p) => s.cells[p], "grid"),
        el("div", "ws-note", "grey: not handed out · blue: in a block of the render node · green: in the product film")));
      const bar = el("div", "ws-bar");
      const fill = el("div", "ws-fill");
      fill.style.width = (100 * s.folded / CONFIG.spp) + "%";
      bar.append(fill);
      col.append(box("Product film", s.sending ? "lit" : "", bar,
        el("div", "ws-note", s.sending ? `fold in progress: chunk ${s.sending.chunk} of ${CONFIG.chunks}` : ""),
        el("div", "ws-note", `${s.folded} of ${CONFIG.spp} passes folded in`)));
      const written = s.phase === "written" || s.phase === "done";
      col.append(box("Image", "dashed" + (written ? " lit" : ""),
        el("div", "ws-note", written ? "denoised and written ✓" : `denoise and write at ${CONFIG.spp} passes`)));
      return col;
    }

    function drawMessages() {
      const col = el("div", "ws-lane");
      col.append(el("div", "ws-colhead", "Messages"));
      const list = el("ol", "ws-msglist");
      s.messages.filter((m) => m.fresh).reverse().forEach((m) => {
        const li = el("li", "ws-msg " + m.dir + (m.fresh ? " fresh" : ""));
        li.append(el("span", "ws-arrow", m.dir === "right" ? "Coordinator ⟶ Render node" : "Coordinator ⟵ Render node"), el("span", "", m.text));
        list.append(li);
      });
      col.append(list);
      return col;
    }

    function drawNode() {
      const col = el("div", "ws-domain ws-r");
      col.append(el("div", "ws-colhead", "Render node"), el("div", "ws-status", s.rNote));
      const queue = el("div", "ws-queue");
      if (s.blocks.length === 0) queue.append(el("span", "ws-note", "empty"));
      s.blocks.forEach((b) => {
        const blk = el("div", "ws-block");
        blk.append(el("div", "ws-note", `block ${span(b.all)} · ${b.left.length} left`),
          cells(b.all, (p) => (b.left.includes(p) ? "queued" : "gone")));
        queue.append(blk);
      });
      col.append(box("Queue of blocks", "", queue,
        el("div", "ws-note", `requests another block at ${BLOCK / 2} passes or fewer`)));
      const devs = el("div", "ws-devs");
      s.devices.forEach((d) => {
        const lane = el("div", "ws-devlane");
        lane.append(box(`${d.name} · ${d.kind}`, "device",
          el("div", "ws-mem", d.memory),
          el("div", "ws-note", d.batch.length ? `batch: ${span(d.batch)}` : "waiting"),
          el("div", "ws-sub", "device film"),
          cells(d.film, (p) => (d.batch.includes(p) ? "rendered now" : "rendered"))));
        lane.append(el("div", "ws-handoff" + (s.handedOff ? " lit" : ""), s.handedOff ? `↓ ${d.copy}; the device film restarts at zero` : `↓ ${d.copy}, when a partial film is due`));
        lane.append(box(`host film of ${d.name}`, "host" + (s.handedOff ? " lit" : ""),
          el("div", "ws-mem", "host memory"),
          cells(d.host, s.handedOff ? "handed" : "rendered")));
        devs.append(lane);
      });
      col.append(devs);
      const sending = s.sending;
      const progress = el("div", "ws-bar");
      const pf = el("div", "ws-fill");
      pf.style.width = sending ? (100 * sending.chunk / CONFIG.chunks) + "%" : "0%";
      progress.append(pf);
      col.append(box("Partial film · host memory", "host" + (sending ? " lit" : ""),
        el("div", sending ? "ws-sent" : "ws-note",
          sending ? `sending to the coordinator: chunk ${sending.chunk} of ${CONFIG.chunks}`
            : `the next one gathers the host films; a partial film is due every T = ${CONFIG.T} ticks`),
        cells(sending ? sending.passes : [], "folded"), progress));
      return col;
    }

    function draw() {
      grid.innerHTML = "";
      grid.append(drawCoordinator(), drawMessages(), drawNode());
    }

    reset();
  }

  document.querySelectorAll(".work-sim").forEach(mount);
})();
