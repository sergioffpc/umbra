// Interactive simulation of one frame between a coordinator node and a render node.
//
// It mounts in each <div class="work-sim"></div>. It shows three columns: the
// coordinator node and its buffers, the messages between the two, and the render
// node with its queue of blocks, its devices and the partial film. One tick is
// one batch, about 100 ms.
//
// The model simplifies: one frame, one render product, one render node, batches
// of a fixed size per device, and a block the size of what the render node
// renders in T.
// The page's `lang` chooses the text, and English stands in for a language
// the tables lack.
(function () {
  // The page's language, and its entry of a table of texts, or English.
  const LANG = document.documentElement.lang.split("-")[0];
  const pick = (texts) => texts[LANG] ?? texts.en;
  const TEXT = pick({
    pt: {
      cpuMemory: "memória do host · NUMA node 0",
      cpuCopy: "cópia na RAM",
      gpuMemory: "memória do GPU",
      gpuCopy: "cópia GPU → host",
      cWaitingNode: "à espera do render node",
      rOpening: "a abrir a cena e a criar os devices",
      requestsBlock: "pede um block de passes",
      rHandOff: "partial film devido: cada device entrega o seu device film ao host film e recomeça a zero",
      partialChunk: (n, chunk, chunks) => `partial film (${n} passes): chunk ${chunk} de ${chunks}`,
      cFoldsChunk: (chunk, chunks) => `faz fold do chunk ${chunk} de ${chunks} no segundo buffer do product film`,
      cLastChunk: (folded, spp) => `último chunk: troca os buffers; o product film tem ${folded} de ${spp} passes`,
      joins: "junta-se, com a identidade da cena",
      cAccepts: "aceita o render node e anuncia o frame",
      rCommits: "faz commit do frame nos devices",
      cWaitingRequests: "à espera de pedidos e de partial films",
      rSending: "envia o partial film, enquanto os devices renderizam",
      rRendering: (tick) => `os devices renderizam um batch cada · tick ${tick}`,
      rDueWhileSending: "partial film devido, mas o anterior ainda sai: os device films aterram nos host films e esperam",
      cWrites: (spp) => `tem os ${spp} passes: faz denoise e escreve a imagem`,
      rNoPasses: "sem passes por renderizar",
      endOfRun: "fim da run",
      cEnds: "imagem escrita; termina a run",
      rExits: "destrói os devices e sai",
      pause: "⏸ Pausa",
      run: "▶ Correr",
      oneStep: "Um passo",
      restart: "Recomeçar",
      slow: "devagar",
      normal: "normal",
      fast: "depressa",
      productPasses: (spp) => `Passes do product (${spp} samples per pixel)`,
      passesLegend: "cinzento: por entregar · azul: num block do render node · verde: no product film",
      foldInProgress: (chunk, chunks) => `fold em curso: chunk ${chunk} de ${chunks}`,
      foldedIn: (folded, spp) => `${folded} de ${spp} passes juntos por fold`,
      image: "Imagem",
      imageWritten: "denoise e escrita ✓",
      imageAt: (spp) => `denoise e escrita aos ${spp} passes`,
      messages: "Mensagens",
      empty: "vazia",
      blockLeft: (span, left) => `block ${span} · faltam ${left}`,
      queueOfBlocks: "Queue de blocks",
      requestsAt: (n) => `pede outro block quando tem ${n} passes ou menos`,
      waiting: "à espera",
      handedOff: (copy) => `↓ ${copy}; o device film recomeça a zero`,
      handOffWhen: (copy) => `↓ ${copy}, quando um partial film é devido`,
      hostFilmOf: (name) => `host film de ${name}`,
      hostMemory: "memória do host",
      partialFilm: "Partial film · memória do host",
      sendingChunk: (chunk, chunks) => `a enviar ao coordinator node: chunk ${chunk} de ${chunks}`,
      nextGathers: (T) => `o próximo junta os host films; um partial film é devido a cada T = ${T} ticks`,
    },
    en: {
      cpuMemory: "host memory · NUMA node 0",
      cpuCopy: "copy in RAM",
      gpuMemory: "GPU memory",
      gpuCopy: "copy GPU → host",
      cWaitingNode: "waiting for the render node",
      rOpening: "opening the scene and creating the devices",
      requestsBlock: "requests a block of passes",
      rHandOff: "partial film due: each device hands its device film to the host film and restarts at zero",
      partialChunk: (n, chunk, chunks) => `partial film (${n} passes): chunk ${chunk} of ${chunks}`,
      cFoldsChunk: (chunk, chunks) => `folds chunk ${chunk} of ${chunks} into the second buffer of the product film`,
      cLastChunk: (folded, spp) => `last chunk: swaps the buffers; the product film holds ${folded} of ${spp} passes`,
      joins: "joins, with the scene identity",
      cAccepts: "accepts the render node and announces the frame",
      rCommits: "commits the frame to the devices",
      cWaitingRequests: "waiting for requests and partial films",
      rSending: "sends the partial film while the devices render",
      rRendering: (tick) => `the devices render one batch each · tick ${tick}`,
      rDueWhileSending: "partial film due, but the previous one is still going out: the device films land in the host films and wait",
      cWrites: (spp) => `has all ${spp} passes: denoises and writes the image`,
      rNoPasses: "no passes left to render",
      endOfRun: "end of the run",
      cEnds: "image written; ends the run",
      rExits: "destroys the devices and exits",
      pause: "⏸ Pause",
      run: "▶ Run",
      oneStep: "One step",
      restart: "Restart",
      slow: "slow",
      normal: "normal",
      fast: "fast",
      productPasses: (spp) => `Passes of the product (${spp} samples per pixel)`,
      passesLegend: "grey: not handed out · blue: in a block of the render node · green: in the product film",
      foldInProgress: (chunk, chunks) => `fold in progress: chunk ${chunk} of ${chunks}`,
      foldedIn: (folded, spp) => `${folded} of ${spp} passes folded in`,
      image: "Image",
      imageWritten: "denoised and written ✓",
      imageAt: (spp) => `denoise and write at ${spp} passes`,
      messages: "Messages",
      empty: "empty",
      blockLeft: (span, left) => `block ${span} · ${left} left`,
      queueOfBlocks: "Queue of blocks",
      requestsAt: (n) => `requests another block at ${n} passes or fewer`,
      waiting: "waiting",
      handedOff: (copy) => `↓ ${copy}; the device film restarts at zero`,
      handOffWhen: (copy) => `↓ ${copy}, when a partial film is due`,
      hostFilmOf: (name) => `host film of ${name}`,
      hostMemory: "host memory",
      partialFilm: "Partial film · host memory",
      sendingChunk: (chunk, chunks) => `sending to the coordinator node: chunk ${chunk} of ${chunks}`,
      nextGathers: (T) => `the next one gathers the host films; a partial film is due every T = ${T} ticks`,
    },
  });

  const CONFIG = {
    spp: 48,
    T: 3,
    chunks: 4,
    devices: [
      { name: "cpu0", kind: "CPU", rate: 1, memory: TEXT.cpuMemory, copy: TEXT.cpuCopy },
      { name: "gpu0", kind: "GPU", rate: 3, memory: TEXT.gpuMemory, copy: TEXT.gpuCopy },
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
        messages: [], cNote: TEXT.cWaitingNode, rNote: TEXT.rOpening,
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
      send("left", TEXT.requestsBlock);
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
      s.rNote = TEXT.rHandOff;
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
      send("left", TEXT.partialChunk(passes.length, chunk, CONFIG.chunks));
      s.cNote = TEXT.cFoldsChunk(chunk, CONFIG.chunks);
      if (chunk < CONFIG.chunks) return;
      passes.forEach((p) => { s.cells[p] = "folded"; });
      s.folded += passes.length;
      s.cNote = TEXT.cLastChunk(s.folded, CONFIG.spp);
      s.done_sending = true;
    }

    function step() {
      s.messages.forEach((m) => { m.fresh = false; });
      s.partialSent = false;
      s.handedOff = false;
      if (s.done_sending) { s.sending = null; s.done_sending = false; }
      s.devices.forEach((d) => { d.batch = []; });
      if (s.phase === "start") {
        send("left", TEXT.joins);
        send("right", "frame 1");
        s.cNote = TEXT.cAccepts;
        s.rNote = TEXT.rCommits;
        s.phase = "render";
      } else if (s.phase === "render") {
        s.tick++;
        s.since++;
        s.cNote = TEXT.cWaitingRequests;
        sendPartial();
        requestBlock();
        renderBatches();
        s.rNote = s.sending
          ? TEXT.rSending
          : TEXT.rRendering(s.tick);
        handOff();
        if (s.handedOff && s.sending && !s.done_sending) {
          s.rNote = TEXT.rDueWhileSending;
        }
        if (s.folded >= CONFIG.spp) {
          s.cNote = TEXT.cWrites(CONFIG.spp);
          s.rNote = TEXT.rNoPasses;
          s.phase = "written";
        }
      } else if (s.phase === "written") {
        send("right", TEXT.endOfRun);
        s.cNote = TEXT.cEnds;
        s.rNote = TEXT.rExits;
        s.phase = "done";
        stop();
      }
      draw();
    }

    function play() {
      if (timer || s.phase === "done") return;
      timer = setInterval(step, Number(speed.value));
      playBtn.textContent = TEXT.pause;
    }
    function stop() {
      clearInterval(timer);
      timer = null;
      playBtn.textContent = TEXT.run;
    }

    root.innerHTML = "";
    const controls = el("div", "ws-controls");
    const playBtn = el("button", "", TEXT.run);
    const stepBtn = el("button", "", TEXT.oneStep);
    const resetBtn = el("button", "", TEXT.restart);
    const speed = el("select");
    [["1200", TEXT.slow], ["600", TEXT.normal], ["200", TEXT.fast]].forEach(([v, t]) => {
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

    function drawCoordinatorNode() {
      const col = el("div", "ws-domain ws-c");
      col.append(el("div", "ws-colhead", "Coordinator"), el("div", "ws-status", s.cNote));
      const all = Array.from({ length: CONFIG.spp }, (_, i) => i);
      col.append(box(TEXT.productPasses(CONFIG.spp), "",
        cells(all, (p) => s.cells[p], "grid"),
        el("div", "ws-note", TEXT.passesLegend)));
      const bar = el("div", "ws-bar");
      const fill = el("div", "ws-fill");
      fill.style.width = (100 * s.folded / CONFIG.spp) + "%";
      bar.append(fill);
      col.append(box("Product film", s.sending ? "lit" : "", bar,
        el("div", "ws-note", s.sending ? TEXT.foldInProgress(s.sending.chunk, CONFIG.chunks) : ""),
        el("div", "ws-note", TEXT.foldedIn(s.folded, CONFIG.spp))));
      const written = s.phase === "written" || s.phase === "done";
      col.append(box(TEXT.image, "dashed" + (written ? " lit" : ""),
        el("div", "ws-note", written ? TEXT.imageWritten : TEXT.imageAt(CONFIG.spp))));
      return col;
    }

    function drawMessages() {
      const col = el("div", "ws-lane");
      col.append(el("div", "ws-colhead", TEXT.messages));
      const list = el("ol", "ws-msglist");
      s.messages.filter((m) => m.fresh).reverse().forEach((m) => {
        const li = el("li", "ws-msg " + m.dir + (m.fresh ? " fresh" : ""));
        li.append(el("span", "ws-arrow", m.dir === "right" ? "Coordinator node ⟶ Render node" : "Coordinator node ⟵ Render node"), el("span", "", m.text));
        list.append(li);
      });
      col.append(list);
      return col;
    }

    function drawNode() {
      const col = el("div", "ws-domain ws-r");
      col.append(el("div", "ws-colhead", "Render node"), el("div", "ws-status", s.rNote));
      const queue = el("div", "ws-queue");
      if (s.blocks.length === 0) queue.append(el("span", "ws-note", TEXT.empty));
      s.blocks.forEach((b) => {
        const blk = el("div", "ws-block");
        blk.append(el("div", "ws-note", TEXT.blockLeft(span(b.all), b.left.length)),
          cells(b.all, (p) => (b.left.includes(p) ? "queued" : "gone")));
        queue.append(blk);
      });
      col.append(box(TEXT.queueOfBlocks, "", queue,
        el("div", "ws-note", TEXT.requestsAt(BLOCK / 2))));
      const devs = el("div", "ws-devs");
      s.devices.forEach((d) => {
        const lane = el("div", "ws-devlane");
        lane.append(box(`${d.name} · ${d.kind}`, "device",
          el("div", "ws-mem", d.memory),
          el("div", "ws-note", d.batch.length ? `batch: ${span(d.batch)}` : TEXT.waiting),
          el("div", "ws-sub", "device film"),
          cells(d.film, (p) => (d.batch.includes(p) ? "rendered now" : "rendered"))));
        lane.append(el("div", "ws-handoff" + (s.handedOff ? " lit" : ""), s.handedOff ? TEXT.handedOff(d.copy) : TEXT.handOffWhen(d.copy)));
        lane.append(box(TEXT.hostFilmOf(d.name), "host" + (s.handedOff ? " lit" : ""),
          el("div", "ws-mem", TEXT.hostMemory),
          cells(d.host, s.handedOff ? "handed" : "rendered")));
        devs.append(lane);
      });
      col.append(devs);
      const sending = s.sending;
      const progress = el("div", "ws-bar");
      const pf = el("div", "ws-fill");
      pf.style.width = sending ? (100 * sending.chunk / CONFIG.chunks) + "%" : "0%";
      progress.append(pf);
      col.append(box(TEXT.partialFilm, "host" + (sending ? " lit" : ""),
        el("div", sending ? "ws-sent" : "ws-note",
          sending ? TEXT.sendingChunk(sending.chunk, CONFIG.chunks)
            : TEXT.nextGathers(CONFIG.T)),
        cells(sending ? sending.passes : [], "folded"), progress));
      return col;
    }

    function draw() {
      grid.innerHTML = "";
      grid.append(drawCoordinatorNode(), drawMessages(), drawNode());
    }

    reset();
  }

  document.querySelectorAll(".work-sim").forEach(mount);
})();
