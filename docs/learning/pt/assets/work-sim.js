// Simulação interativa de um frame entre um coordinator e um render node.
//
// Monta-se em cada <div class="work-sim"></div>. Mostra três colunas: o
// coordinator e os seus buffers, as mensagens entre os dois, e o render node
// com a sua queue de blocks, os seus devices e o partial film. Um tick vale
// um batch, cerca de 100 ms.
//
// O modelo simplifica: um frame, um render product, um render node, batches
// de tamanho fixo por device, e um block do tamanho do que o render node
// renderiza em T.
(function () {
  const CONFIG = {
    spp: 48,
    T: 3,
    chunks: 4,
    devices: [
      { name: "cpu0", kind: "CPU", rate: 1, memory: "memória do host · NUMA node 0", copy: "cópia na RAM" },
      { name: "gpu0", kind: "GPU", rate: 3, memory: "memória do GPU", copy: "cópia GPU → host" },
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
        messages: [], cNote: "à espera do render node", rNote: "a abrir a cena e a criar os devices",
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
      send("left", "pede um block de passes");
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

    // Swap and zero: depois do seu batch, cada device entrega o seu device
    // film ao seu host film e recomeça o device film a zero passes.
    function handOff() {
      const filmed = s.devices.reduce((n, d) => n + d.film.length, 0);
      const last = s.next >= CONFIG.spp && queued() === 0;
      if (filmed === 0 || (s.since < CONFIG.T && !last)) return;
      s.devices.forEach((d) => { d.host.push(...d.film); d.film = []; });
      s.handedOff = true;
      s.since = 0;
      s.rNote = "partial film devido: cada device entrega o seu device film ao host film e recomeça a zero";
    }

    // Take: o partial film junta os host films de todos os devices e
    // esvazia-os; depois envia-se em chunks, um por passo. Enquanto sai,
    // os devices continuam a entregar aos seus host films, e o take
    // seguinte espera que o envio acabe.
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
      send("left", `partial film (${passes.length} passes): chunk ${chunk} de ${CONFIG.chunks}`);
      s.cNote = `faz fold do chunk ${chunk} de ${CONFIG.chunks} no segundo buffer do product film`;
      if (chunk < CONFIG.chunks) return;
      passes.forEach((p) => { s.cells[p] = "folded"; });
      s.folded += passes.length;
      s.cNote = `último chunk: troca os buffers; o product film tem ${s.folded} de ${CONFIG.spp} passes`;
      s.done_sending = true;
    }

    function step() {
      s.messages.forEach((m) => { m.fresh = false; });
      s.partialSent = false;
      s.handedOff = false;
      if (s.done_sending) { s.sending = null; s.done_sending = false; }
      s.devices.forEach((d) => { d.batch = []; });
      if (s.phase === "start") {
        send("left", "junta-se, com a identidade da cena");
        send("right", "frame 1");
        s.cNote = "aceita o render node e anuncia o frame";
        s.rNote = "faz commit do frame nos devices";
        s.phase = "render";
      } else if (s.phase === "render") {
        s.tick++;
        s.since++;
        s.cNote = "à espera de pedidos e de partial films";
        sendPartial();
        requestBlock();
        renderBatches();
        s.rNote = s.sending
          ? "envia o partial film, enquanto os devices renderizam"
          : `os devices renderizam um batch cada · tick ${s.tick}`;
        handOff();
        if (s.handedOff && s.sending && !s.done_sending) {
          s.rNote = "partial film devido, mas o anterior ainda sai: os device films aterram nos host films e esperam";
        }
        if (s.folded >= CONFIG.spp) {
          s.cNote = `tem os ${CONFIG.spp} passes: faz denoise e escreve a imagem`;
          s.rNote = "sem passes por renderizar";
          s.phase = "written";
        }
      } else if (s.phase === "written") {
        send("right", "fim da run");
        s.cNote = "imagem escrita; termina a run";
        s.rNote = "destrói os devices e sai";
        s.phase = "done";
        stop();
      }
      draw();
    }

    function play() {
      if (timer || s.phase === "done") return;
      timer = setInterval(step, Number(speed.value));
      playBtn.textContent = "⏸ Pausa";
    }
    function stop() {
      clearInterval(timer);
      timer = null;
      playBtn.textContent = "▶ Correr";
    }

    root.innerHTML = "";
    const controls = el("div", "ws-controls");
    const playBtn = el("button", "", "▶ Correr");
    const stepBtn = el("button", "", "Um passo");
    const resetBtn = el("button", "", "Recomeçar");
    const speed = el("select");
    [["1200", "devagar"], ["600", "normal"], ["200", "depressa"]].forEach(([v, t]) => {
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
      col.append(box(`Passes do product (${CONFIG.spp} samples per pixel)`, "",
        cells(all, (p) => s.cells[p], "grid"),
        el("div", "ws-note", "cinzento: por entregar · azul: num block do render node · verde: no product film")));
      const bar = el("div", "ws-bar");
      const fill = el("div", "ws-fill");
      fill.style.width = (100 * s.folded / CONFIG.spp) + "%";
      bar.append(fill);
      col.append(box("Product film", s.sending ? "lit" : "", bar,
        el("div", "ws-note", s.sending ? `fold em curso: chunk ${s.sending.chunk} de ${CONFIG.chunks}` : ""),
        el("div", "ws-note", `${s.folded} de ${CONFIG.spp} passes juntos por fold`)));
      const written = s.phase === "written" || s.phase === "done";
      col.append(box("Imagem", "dashed" + (written ? " lit" : ""),
        el("div", "ws-note", written ? "denoise e escrita ✓" : `denoise e escrita aos ${CONFIG.spp} passes`)));
      return col;
    }

    function drawMessages() {
      const col = el("div", "ws-lane");
      col.append(el("div", "ws-colhead", "Mensagens"));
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
      if (s.blocks.length === 0) queue.append(el("span", "ws-note", "vazia"));
      s.blocks.forEach((b) => {
        const blk = el("div", "ws-block");
        blk.append(el("div", "ws-note", `block ${span(b.all)} · faltam ${b.left.length}`),
          cells(b.all, (p) => (b.left.includes(p) ? "queued" : "gone")));
        queue.append(blk);
      });
      col.append(box("Queue de blocks", "", queue,
        el("div", "ws-note", `pede outro block quando tem ${BLOCK / 2} passes ou menos`)));
      const devs = el("div", "ws-devs");
      s.devices.forEach((d) => {
        const lane = el("div", "ws-devlane");
        lane.append(box(`${d.name} · ${d.kind}`, "device",
          el("div", "ws-mem", d.memory),
          el("div", "ws-note", d.batch.length ? `batch: ${span(d.batch)}` : "à espera"),
          el("div", "ws-sub", "device film"),
          cells(d.film, (p) => (d.batch.includes(p) ? "rendered now" : "rendered"))));
        lane.append(el("div", "ws-handoff" + (s.handedOff ? " lit" : ""), s.handedOff ? `↓ ${d.copy}; o device film recomeça a zero` : `↓ ${d.copy}, quando um partial film é devido`));
        lane.append(box(`host film de ${d.name}`, "host" + (s.handedOff ? " lit" : ""),
          el("div", "ws-mem", "memória do host"),
          cells(d.host, s.handedOff ? "handed" : "rendered")));
        devs.append(lane);
      });
      col.append(devs);
      const sending = s.sending;
      const progress = el("div", "ws-bar");
      const pf = el("div", "ws-fill");
      pf.style.width = sending ? (100 * sending.chunk / CONFIG.chunks) + "%" : "0%";
      progress.append(pf);
      col.append(box("Partial film · memória do host", "host" + (sending ? " lit" : ""),
        el("div", sending ? "ws-sent" : "ws-note",
          sending ? `a enviar ao coordinator: chunk ${sending.chunk} de ${CONFIG.chunks}`
            : `o próximo junta os host films; um partial film é devido a cada T = ${CONFIG.T} ticks`),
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
