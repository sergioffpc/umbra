// Exercise components that the lessons share.
//
// Question: <div class="q" data-correct="N"> with <div class="prompt">,
// <div class="opts"> of buttons and <div class="why">. N counts from 0.
// Recall: <div class="recall"> with a <textarea>, a <button class="reveal">
// and <div class="answer">.
// Score: each <p class="score"></p> shows the first-try hits across the whole page.
// The page's `lang` chooses the text, and English stands in for a language
// the tables lack.
(function () {
  // The page's language, and its entry of a table of texts, or English.
  const LANG = document.documentElement.lang.split("-")[0];
  const pick = (texts) => texts[LANG] ?? texts.en;
  const TEXT = pick({
    pt: {
      allAnswered: (right, total) => `Acertaste ${right} de ${total} à primeira.`,
      answered: (answered, total) => `${answered} de ${total} respondidas.`,
      confirmReveal: "Ainda não escreveste quase nada. Tentar de memória é o que fixa. Ver mesmo assim?",
    },
    en: {
      allAnswered: (right, total) => `You got ${right} of ${total} right on the first try.`,
      answered: (answered, total) => `${answered} of ${total} answered.`,
      confirmReveal: "You have written almost nothing yet. Recalling from memory is what makes it stick. Show the answer anyway?",
    },
  });

  const questions = Array.from(document.querySelectorAll(".q"));
  const scores = Array.from(document.querySelectorAll(".score"));
  let right = 0;
  let answered = 0;

  function showScore() {
    const text = answered === questions.length
      ? TEXT.allAnswered(right, questions.length)
      : TEXT.answered(answered, questions.length);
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
          !confirm(TEXT.confirmReveal)) {
        return;
      }
      recall.classList.add("revealed");
      reveal.disabled = true;
    });
  });

  showScore();
})();
