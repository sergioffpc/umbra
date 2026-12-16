# Mission: a engenharia do umbra, até ao integrator

## Why
Fazer o onboarding de um contribuidor novo no umbra: mostrar-lhe onde está cada coisa e porquê, sem depender do agente para o explicar. O projeto cresceu mais depressa do que o consegui absorver.

## Success looks like
- Desenho de memória o fluxo de `umbra render`, do comando aos ficheiros, e digo que módulo e que processo faz cada passo.
- Explico o papel de cada módulo de `src/` e as regras do grafo entre eles, com o ADR que as decide.
- Digo onde mexer para uma mudança típica (um device, uma mensagem do protocolo, uma regra de lint) e que checks a vão travar.
- Explico o processo: forge, checks, CI, ADRs, issues e PRs.

## Constraints
- Começo do zero: perdi o mapa geral e o código.
- Lições curtas, em pt-PT, com os termos do GLOSSARY.md em inglês.

## Out of scope
- O integrator e a teoria de rendering (`sampling`, `camera`, `film`, `light`, `material`): são outra frente, noutro workspace. Aqui só entram como caixas no mapa.
