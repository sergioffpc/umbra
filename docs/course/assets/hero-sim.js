// The four wavelengths of a path, led by a hero (ADR 0050).
//
// Mounts in each <div class="hero-sim"></div>. A slider picks the sampler's
// uniform number u; the hero is 360 + u · 470 nm, and the other three sit a
// quarter of the visible range from it, wrapping around the range.
// The page's `lang` chooses the text, and English stands in for a language
// the tables lack.
// Source: docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md.
(function () {
  // The page's language, and its entry of a table of texts, or English.
  const LANG = document.documentElement.lang.split("-")[0];
  const pick = (texts) => texts[LANG] ?? texts.en;
  const TEXT = pick({
    pt: {
      slider: "u do sampler:",
      note: "Arrasta o slider. Os quatro mantêm-se a 117,5 nm uns dos outros, e cada um é uniforme no intervalo.",
      hero: "<strong>herói</strong>: escolhe as direções do path",
      number: (v, digits) => v.toFixed(digits).replace(".", ","),
    },
    en: {
      slider: "sampler u:",
      note: "Drag the slider. The four stay 117.5 nm apart, and each is uniform over the range.",
      hero: "<strong>hero</strong>: picks the path's directions",
      number: (v, digits) => v.toFixed(digits),
    },
  });

  const MIN = 360;
  const MAX = 830;
  const SPAN = MAX - MIN;

  // An approximate color for a wavelength, for the drawing only.
  function colorOf(nm) {
    let r = 0, g = 0, b = 0;
    if (nm < 440) { r = (440 - nm) / 80; b = 1; }
    else if (nm < 490) { g = (nm - 440) / 50; b = 1; }
    else if (nm < 510) { g = 1; b = (510 - nm) / 20; }
    else if (nm < 580) { r = (nm - 510) / 70; g = 1; }
    else if (nm < 645) { r = 1; g = (645 - nm) / 65; }
    else { r = 1; }
    let fade = 1;
    if (nm < 420) fade = 0.3 + 0.7 * (nm - MIN) / 60;
    else if (nm > 700) fade = 0.3 + 0.7 * (MAX - nm) / 130;
    const c = (v) => Math.round(255 * Math.max(0, Math.min(1, v * fade)));
    return `rgb(${c(r)}, ${c(g)}, ${c(b)})`;
  }

  function wavelengths(u) {
    return [0, 1, 2, 3].map((k) => MIN + ((u + k / 4) % 1) * SPAN);
  }

  function mount(root) {
    root.innerHTML = `
      <label class="hs-label">${TEXT.slider} <input type="range" min="0" max="0.999" step="0.001" value="0.31"> <span class="hs-u"></span></label>
      <div class="hs-band"></div>
      <div class="hs-axis"><span>360 nm</span><span>830 nm</span></div>
      <ol class="hs-list"></ol>
      <p class="hs-note">${TEXT.note}</p>`;
    const input = root.querySelector("input");
    const band = root.querySelector(".hs-band");
    const list = root.querySelector(".hs-list");
    const uText = root.querySelector(".hs-u");

    const stops = [];
    for (let nm = MIN; nm <= MAX; nm += 10) stops.push(`${colorOf(nm)} ${((nm - MIN) / SPAN) * 100}%`);
    band.style.background = `linear-gradient(to right, ${stops.join(", ")})`;

    function draw() {
      const u = Number(input.value);
      uText.textContent = TEXT.number(u, 3);
      band.querySelectorAll(".hs-mark").forEach((m) => m.remove());
      list.innerHTML = "";
      wavelengths(u).forEach((nm, k) => {
        const mark = document.createElement("div");
        mark.className = k === 0 ? "hs-mark hero" : "hs-mark";
        mark.style.left = `${((nm - MIN) / SPAN) * 100}%`;
        mark.textContent = k === 0 ? "H" : String(k);
        band.appendChild(mark);
        const item = document.createElement("li");
        item.innerHTML = `<span class="hs-swatch" style="background:${colorOf(nm)}"></span>` +
          `${TEXT.number(nm, 1)} nm` + (k === 0 ? ` · ${TEXT.hero}` : "");
        list.appendChild(item);
      });
    }
    input.addEventListener("input", draw);
    draw();
  }

  document.querySelectorAll(".hero-sim").forEach(mount);
})();
