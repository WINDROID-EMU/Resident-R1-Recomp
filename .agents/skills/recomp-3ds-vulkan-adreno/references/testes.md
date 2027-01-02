# Testes

## Camadas
1. **Unidade, no PC:** decodificador de comandos, Morton, cada formato de textura, float24, tradução de endereço.
2. **Shader:** cada opcode e operação TEV executado na GPU em compute/offscreen e comparado com o interpretador de referência, com casos de borda (0, inf, NaN, negativo, saturação).
3. **Cena sintética no aparelho:** uma por função de depth, stencil, blend, logic op, wrap, cull, scissor include/exclude.
4. **Replay de quadro capturado no aparelho:** readback do VkImage e diff.
5. **Jogo:** roteiro fixo com entrada gravada.
6. **Estresse:** 30 min (temperatura e memória), 100 ciclos pause/resume, rotação, cache corrompido, pouco espaço em disco.

## Referência
Renderizador por software do Azahar (`src/video_core/renderer_software`), com commit anotado, em 1x e sem filtros. Ele também pode errar: quando houver dúvida, vale um 3DS real com homebrew de teste.

## Critério de imagem
- Comparar em 1x, mesmo formato e orientação.
- Meta: diferença máxima de 1/255 por canal. Diferença só em bordas de triângulo exige justificativa escrita e limite de porcentagem.
- `python scripts/diff_frames.py referencia/ saida/ --tol 1 --max-pct 0`
- Depois, conferir 2x/3x visualmente: linhas entre tiles, sangramento de sprite, efeitos de tela deslocados.
- Faça o teste falhar de propósito uma vez (troque um canal). Se passar, o teste não presta.

## Desempenho
Medir em release, sem validação, com temperatura inicial parecida: tempo de GPU por passada (timestamp queries), tempo de CPU da thread de render, percentis 50/95/99 do quadro, draws e render passes por quadro, misses de shader, memória. Orçamento: 33,3 ms (30 fps) ou 16,7 ms (60 fps).

## Sintoma -> onde olhar
| Sintoma | Suspeitos |
|---|---|
| tela preta | endereço físico, DisplayTransfer, driver errado, layout de imagem |
| imagem girada/espelhada | rotação das telas, origem da textura, viewport |
| faces faltando | winding após flip, z [-w,0], culling |
| z-fighting | escala/offset, W-buffer, formato de depth |
| textura embaralhada | Morton, ordem de blocos ETC1, stride |
| cores erradas | ordem de canais, swizzle, operandos TEV |
| personagem escuro/claro | quaternion, LUT, config de luz |
| transição ou blur quebrado | cache de superfícies, aliasing |
| engasgo | compilação de pipeline no quadro, readback síncrono |
| jogo trava esperando | interrupção GSP não sinalizada |

## Matriz
Registrar por linha: aparelho, Adreno, Android, driver e versão, resolução, cenas, diff, FPS p95, falhas. Célula sem execução fica "não testado", nunca "passou".
