// Exercise components that the lessons share.
//
// Question: <div class="q" data-correct="N"> with <div class="prompt">,
// <div class="opts"> of buttons and <div class="why">. N counts from 0.
// Recall: <div class="recall"> with a <textarea>, a <button class="reveal">
// and <div class="answer">.
// Score: each <p class="score"></p> shows the first-try hits across the whole page.
(function () {
  const questions = Array.from(document.querySelectorAll(".q"));
  const scores = Array.from(document.querySelectorAll(".score"));
  let right = 0;
  let answered = 0;

  function showScore() {
    const text = answered === questions.length
      ? `You got ${right} of ${questions.length} right on the first try.`
      : `${answered} of ${questions.length} answered.`;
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
          !confirm("You have written almost nothing yet. Recalling from memory is what makes it stick. Show the answer anyway?")) {
        return;
      }
      recall.classList.add("revealed");
      reveal.disabled = true;
    });
  });

  showScore();
})();
