# Coordinator e render node: o fluxo de um frame está dominado

O utilizador acertou as 15 perguntas da lição 1: quem faz o quê entre o coordinator e o render node, a hierarquia run → frame → render product → sample pass → block → batch, quem pede os blocks, e o fold. Pode-se partir daqui sem repetir o mapa dos dois processos.

## Evidence
Acertou todas as perguntas da lição 1. Pelo caminho, as próprias perguntas mostraram e corrigiram quatro ideias:
- Descrevia frame → passes sem o render product; aprendeu que um frame tem um ou mais render products, e que os passes se contam por product frame.
- Perguntou se o partial film podia ser o host film; aprendeu que são separados para que os devices entreguem enquanto um partial film sai.
- Achava que, num CPU, o host film era o próprio device film; aprendeu que são dois buffers na RAM, e a entrega é uma cópia entre eles.
- Perguntou se um `umbra join` ignora o Ctrl-C; aprendeu que só o render node do `fork` o ignora.

## Implications
O utilizador pensa em buffers e em quem os possui ao mesmo tempo. As próximas lições ganham com simulações no estilo A (domínios em caixas, buffers, mensagens). O vocabulário device film / host film / partial film / product film está fixado (issue #918).
