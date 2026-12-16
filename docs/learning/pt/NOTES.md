# Notes

## Preferências
- Conversa em pt-PT; termos do GLOSSARY.md em inglês (device, render node, coordinator, commit…).
- Uma pergunta de cada vez quando entrevisto.
- Respostas curtas.
- O glossário deste workspace é o GLOSSARY.md do repositório: não duplicar.
- Fluxos: listas numeradas com o ator por extenso em prefixo (Coordinator:, Render node:, Delegate:, Device:), nunca diagramas ASCII de sequência.
- Fluxos ao nível macro: o que acontece, não como está implementado (sem nomes de mensagens, sockets, sinais).
- Exercícios só de escolha múltipla: nada de resposta aberta, que é difícil de avaliar.
- Simulações simples: um caso, os atores lado a lado, as mensagens entre eles e os buffers de cada um.
- Abrir lições com `"$BROWSER" <ficheiro>` (VS Code no devcontainer).

## Plano provisório (ajustar à zona de desenvolvimento proximal)
1. Uma render, dois processos (coordinator / render node). ✔ escrita
2. Como a cena chega aos devices: delegate, host copies, change sets, commit. ✔ escrita
3. Os módulos de `src/` e o grafo entre eles (§5 Level 1; `forge lint --only modules`). ✔ escrita
4. Os objetivos de qualidade por prioridade, e como explicam as decisões.
5. Sample passes de um counter; films e partial films (ADR 0021, 0058).
6. Coordinator e render nodes em cluster: T, discovery, token (0024, 0038, 0040).
7. Run directory, checkpoint, suspend/resume (0026, 0039).
8. Conceitos transversais: hot path, erros, threads, safety (§8).
9. O processo: forge, checks, CI, ADRs, issues e PRs.
10. Exercício final: fazer o onboarding de um contribuidor imaginário.

Cada sessão começa com uma recordação de memória da lição anterior (espaçamento).
