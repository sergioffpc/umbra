// A Monte Carlo estimator of one path, between two walls that reflect each other.
//
// Mounts in each <div class="estimator-sim"></div>. Each vertex receives the
// direct light D = 1 and passes on half the light it receives (albedo 0.5). The
// right value is D (1 + 0.5 + 0.25 + …) = 2. Cutting every path at a fixed
// number of vertices darkens the image; Russian roulette keeps the mean, at the
// cost of noise. The page's `lang` chooses the text, and English stands in for
// a language the tables lack.
// Source: include/umbra/render/backend/integrator/path_throughput.h and indirect_light.h.
(function () {
  // The page's language, and its entry of a table of texts, or English.
  const LANG = document.documentElement.lang.split("-")[0];
  const pick = (texts) => texts[LANG] ?? texts.en;
  const TEXT = pick({
    pt: {
      cut: "Cortar o path ao fim de N vértices",
      roulette: "Russian roulette",
      reset: "Recomeçar",
      samples: "Samples",
      last: "Último sample",
      mean: "Média",
      right: "Valor certo",
      cost: "Vértices por path, em média",
      number: (v, digits) => v.toFixed(digits).replace(".", ","),
    },
    en: {
      cut: "Cut the path after N vertices",
      roulette: "Russian roulette",
      reset: "Start over",
      samples: "Samples",
      last: "Last sample",
      mean: "Mean",
      right: "Right value",
      cost: "Vertices per path, on average",
      number: (v, digits) => v.toFixed(digits),
    },
  });

  const DIRECT = 1;
  const ALBEDO = 0.5;
  const TRUE_VALUE = DIRECT / (1 - ALBEDO);
  const MOST_SURVIVAL = 0.95;
  const BOUNCES_BEFORE_ROULETTE = 1;

  // One sample: the light a path brings to the camera, and how many vertices
  // it visited. The roulette follows path_throughput.h: q is β, at most
  // MOST_SURVIVAL, and a path that goes on divides β by q.
  function samplePath(mode, cut) {
    let beta = 1;
    let light = 0;
    for (let bounce = 0; ; bounce += 1) {
      light += beta * DIRECT;
      beta *= ALBEDO;
      if (mode === "cut") {
        if (bounce + 1 >= cut) return { light, vertices: bounce + 1 };
      } else if (bounce + 1 >= BOUNCES_BEFORE_ROULETTE) {
        const q = Math.min(beta, MOST_SURVIVAL);
        if (Math.random() >= q) return { light, vertices: bounce + 1 };
        beta /= q;
      }
    }
  }

  function mount(root) {
    root.innerHTML = `
      <div class="es-controls">
        <select class="es-mode">
          <option value="cut">${TEXT.cut}</option>
          <option value="roulette">${TEXT.roulette}</option>
        </select>
        <label class="es-cut">N = <input type="range" min="1" max="8" value="2"> <span></span></label>
      </div>
      <div class="es-controls">
        <button data-n="1">+1 sample</button><button data-n="10">+10</button><button data-n="1000">+1000</button>
        <button class="es-reset">${TEXT.reset}</button>
      </div>
      <svg class="es-plot" viewBox="0 0 300 120" preserveAspectRatio="none"></svg>
      <table class="es-figures">
        <tr><td>${TEXT.samples}</td><td class="es-count"></td></tr>
        <tr><td>${TEXT.last}</td><td class="es-last"></td></tr>
        <tr><td>${TEXT.mean}</td><td class="es-mean"></td></tr>
        <tr><td>${TEXT.right}</td><td>${TEXT.number(TRUE_VALUE, 3)}</td></tr>
        <tr><td>${TEXT.cost}</td><td class="es-cost"></td></tr>
      </table>`;
    const mode = root.querySelector(".es-mode");
    const cutLabel = root.querySelector(".es-cut");
    const cut = cutLabel.querySelector("input");
    const cutText = cutLabel.querySelector("span");
    const plot = root.querySelector(".es-plot");
    let samples = [];
    let means = [];

    function draw() {
      cutText.textContent = cut.value;
      cutLabel.style.visibility = mode.value === "cut" ? "visible" : "hidden";
      const n = samples.length;
      const sum = samples.reduce((a, s) => a + s.light, 0);
      const vertices = samples.reduce((a, s) => a + s.vertices, 0);
      root.querySelector(".es-count").textContent = String(n);
      root.querySelector(".es-last").textContent = n ? TEXT.number(samples[n - 1].light, 3) : "—";
      root.querySelector(".es-mean").textContent = n ? TEXT.number(sum / n, 3) : "—";
      root.querySelector(".es-cost").textContent = n ? TEXT.number(vertices / n, 2) : "—";
      const y = (v) => 120 - Math.min(v, 4) * 30;
      const step = Math.max(1, Math.floor(means.length / 300));
      const points = means.filter((_, i) => i % step === 0)
        .map((m, i, all) => `${(i / Math.max(1, all.length - 1)) * 300},${y(m)}`).join(" ");
      plot.innerHTML = `<line class="es-true" x1="0" x2="300" y1="${y(TRUE_VALUE)}" y2="${y(TRUE_VALUE)}"/>` +
        (points ? `<polyline class="es-line" points="${points}"/>` : "");
    }

    function reset() { samples = []; means = []; draw(); }

    root.querySelectorAll("button[data-n]").forEach((button) => {
      button.addEventListener("click", () => {
        let sum = samples.reduce((a, s) => a + s.light, 0);
        for (let i = 0; i < Number(button.dataset.n); i += 1) {
          const s = samplePath(mode.value, Number(cut.value));
          samples.push(s);
          sum += s.light;
          means.push(sum / samples.length);
        }
        draw();
      });
    });
    root.querySelector(".es-reset").addEventListener("click", reset);
    mode.addEventListener("change", reset);
    cut.addEventListener("input", reset);
    draw();
  }

  document.querySelectorAll(".estimator-sim").forEach(mount);
})();
