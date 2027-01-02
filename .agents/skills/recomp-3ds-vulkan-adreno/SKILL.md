---
name: recomp-3ds-vulkan-adreno
description: Renderizador nativo Vulkan 1.3 para recompilação estática de jogos de 3DS no Android, com alvo em Adreno 6xx e driver Turnip. Use sempre que o assunto for recompilação ou port de 3DS com gráficos, PICA200, TEV, shaders DVLB/SHBIN, command lists da GPU, Turnip, Adreno, tela preta, erro gráfico, stutter ou FPS baixo, mesmo que a pessoa não peça "renderizador" pelo nome.
---

# Render nativo de 3DS em Vulkan (Adreno 6xx / Turnip)

Responda no idioma do usuário, direto, sem elogio e sem prometer o que não foi medido. Fato sobre hardware, driver ou API se confirma em fonte primária (3dbrew, documentação do Mesa, especificação Vulkan, código do driver) antes de virar código.

## 1. O que "deixar de depender do PICA200" significa

O jogo continua descrevendo o desenho em termos de PICA200 (registradores, bytecode de shader, LUTs). Isso não some. O que se elimina é a **emulação em tempo de execução**.

| Nível | O que acontece | Uso |
|---|---|---|
| 1. Emulação | interpreta registradores e shaders durante o jogo | só como andaime temporário |
| 2. HLE nativo | estado PICA vira pipeline Vulkan; shaders convertidos para SPIR-V antes | **alvo genérico, vale para qualquer jogo** |
| 3. Render próprio | funções gráficas do jogo recompilado são substituídas por código Vulkan | por jogo, exige engenharia reversa |

Nunca diga que o PICA200 foi removido se o projeto está no nível 2.

## 2. Arquitetura

```
código ARM11 recompilado
  -> fronteira GSP/GX (ProcessCommandList, MemoryFill, DisplayTransfer,
     TextureCopy, DMA, flush de cache, interrupções)
  -> decodificador de comandos -> estado PICA imutável por draw
  -> chave de pipeline + recursos (vértices, texturas, LUTs, uniforms)
  -> cache de superfícies (VRAM/FCRAM <-> VkImage)
  -> backend Vulkan (dynamic rendering, sync2) -> swapchain
Offline (AOT): shaders DVLB + combinações capturadas -> SPIR-V + manifesto de pipelines
```

Regra: a fronteira GSP/GX e o estado PICA não conhecem Vulkan. Assim dá para testar o decodificador no PC e trocar o backend sem tocar no jogo.

Intercepte primeiro na command list (genérico). Hooks em funções da biblioteca gráfica do jogo são nível 3.

## 3. Base de referência

Nenhum subsistema é projetado do zero. Antes de cada fase, leia `references/renderizadores-referencia.md`, abra o arquivo indicado no renderizador consolidado e registre o que foi aproveitado e a licença. A referência é esse conjunto de projetos; não use repositórios do usuário como modelo, a menos que ele peça.

## 4. Fases (em ordem; cada uma tem um portão)

| Fase | Entrega | Portão |
|---|---|---|
| F0 | Captura de quadros (command lists, memória referenciada, LUTs, uniforms, imagem de referência) e **replayer** que roda a captura no aparelho sem o jogo | replayer abre a captura; referência salva |
| F1 | Vulkan no Turnip: carga do driver, features, swapchain, ciclo de vida Android | log com driverID = Turnip, validação sem erros, 100 ciclos pause/resume |
| F2 | Memória, MemoryFill, DisplayTransfer, TextureCopy, rotação das telas | padrões de teste com cor, orientação e escala corretas |
| F3 | Geometria: loaders de vértice, shader VS/GS em SPIR-V, montagem, viewport, clipping, profundidade | posições e silhuetas batem; `spirv-val` limpo |
| F4 | Texturas (14 formatos, Morton, mips, wrap, cubo) | cada formato com teste byte a byte |
| F5 | TEV, combiner buffer, alpha test, fog | cada operação e operando testado |
| F6 | Depth, stencil, blend, logic op, máscaras, scissor | cenas sintéticas por função |
| F7 | Iluminação por fragmento, textura procedural, sombras, gas | cada config de luz e LUT usada pelo jogo |
| F8 | Cache de superfícies: render-to-texture, aliasing, feedback, leitura pela CPU | efeitos de tela (blur, reflexo, transição) corretos |
| F9 | AOT de shaders, pipeline cache, sem compilação travando o quadro | 10 min sem pico acima do orçamento; miss = 0 no modo estrito |
| F10 | Otimização Adreno | ganho medido no aparelho, sem regressão de imagem |
| F11 | Matriz de aparelhos e jogo completo | roteiro jogado em Adreno 6xx real |

Antes de F2 a F8 leia `references/pica200-para-vulkan.md`. Antes de F1, F9 e F10 leia `references/adreno-turnip.md`. Para qualquer portão leia `references/testes.md`.

## 5. Regras de evidência (o que impede "feito" falso)

- Módulo que o executável do app não alcança **não está implementado**. Confira com `python scripts/check_wiring.py <repo> --modules <pasta de headers>` e com o link map.
- Teste de render que não envia trabalho para a GPU não é teste de render.
- Referência gerada pelo próprio código testado é inválida. Referência vem do renderizador por software do Azahar ou de um 3DS real.
- Número de desempenho exige aparelho, build, driver, cena, resolução e método. Sem isso, não escreva o número.
- Resultado em Adreno 7xx/8xx não valida 6xx.
- Não relaxe tolerância nem pule teste para passar.
- Recurso não implementado registra `PICA_UNIMPLEMENTED(nome, valor)` uma vez por estado, usa um fallback visível e entra na lista de pendências. Nunca retorne sucesso em silêncio.

Relatório de fim de fase: comando executado, aparelho, `driverName`/`driverInfo`, erros de validação, relatório de diff, pendências, o que **não** foi testado.

## 6. Legal

Não distribua ROM, assets nem shaders extraídos: o usuário gera o pacote a partir do próprio dump. Azahar é GPL: copiar código dele obriga a licença compatível. Em projeto clean room, use só 3dbrew e testes próprios, e o Azahar apenas como caixa-preta de referência.
