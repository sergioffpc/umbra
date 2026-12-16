// Componentes de exercício partilhados pelas lições.
//
// Pergunta: <div class="q" data-correct="N"> com <div class="prompt">,
// <div class="opts"> de botões e <div class="why">. N conta a partir de 0.
// Recordação: <div class="recall"> com <textarea>, um <button class="reveal">
// e <div class="answer">.
// Pontuação: cada <p class="score"></p> mostra os acertos à primeira tentativa, na página toda.
(function () {
  const questions = Array.from(document.querySelectorAll(".q"));
  const scores = Array.from(document.querySelectorAll(".score"));
  let right = 0;
  let answered = 0;

  function showScore() {
    const text = answered === questions.length
      ? `Acertaste ${right} de ${questions.length} à primeira.`
      : `${answered} de ${questions.length} respondidas.`;
    scores.forEach((score) => { score.textContent = text; });
  }

  questions.forEach((q) => {
    const correct = Number(q.dataset.correct);
    const buttons = Array.from(q.querySelectorAll(".opts button"));
    buttons.forEach((button, index) => {
      button.addEventListener("click", () => {
        if (q.classList.contains("done")) return;
        q.classList.add("done");
        answered += 1;
        if (index === correct) right += 1;
        buttons.forEach((b, i) => {
          b.disabled = true;
          if (i === correct) b.classList.add("right");
          else if (i === index) b.classList.add("wrong");
        });
        showScore();
      });
    });
  });

  document.querySelectorAll(".recall").forEach((recall) => {
    const reveal = recall.querySelector("button.reveal");
    const text = recall.querySelector("textarea");
    reveal.addEventListener("click", () => {
      if (text && text.value.trim().length < 20 &&
          !confirm("Ainda não escreveste quase nada. Tentar de memória é o que fixa. Ver mesmo assim?")) {
        return;
      }
      recall.classList.add("revealed");
      reveal.disabled = true;
    });
  });

  showScore();
})();
