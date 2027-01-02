# PICA200 -> Vulkan: mapa completo

Confirme bits e endereços em 3dbrew (GPU/Internal_Registers) e compare com `src/video_core/pica/regs_*.h` do Azahar. Cada item abaixo precisa de implementação **e** teste.

## Índice
1. Comandos e memória  2. Telas e framebuffer  3. Vértices  4. Shaders  5. Raster e profundidade  6. Texturas  7. Procedural  8. TEV  9. Iluminação  10. Fog, sombra, gas  11. Saída  12. Superfícies

## 1. Comandos e memória
- Command list: pares parâmetro/cabeçalho (ID, máscara de bytes, contagem extra, escrita consecutiva), alinhamento, encadeamento de listas, FINALIZE.
- Respeite a máscara de bytes: escrita parcial preserva os outros bytes.
- Draws: DRAWARRAYS e DRAWELEMENTS; modo imediato via atributo fixo índice 0xF.
- Registradores guardam endereços físicos: tabela única de tradução para VRAM (6 MB) e FCRAM.
- Operações GX: MemoryFill (clear), DisplayTransfer, TextureCopy, RequestDma, flush de cache.
- Interrupções GSP (P3D, PPF, PSC0/1, VBlank ~59,8 Hz) precisam ser sinalizadas na ordem certa, senão o jogo trava ou acelera.

## 2. Telas e framebuffer
- Superior 400x240 (800x240 no modo largo; um buffer por olho no 3D), inferior 320x240.
- Os buffers são girados 90° (altura 240 na largura) e as origens diferem: trate rotação e flip em **um único lugar**.
- Render targets são em tiles 8x8 Morton; a GPU usa imagem linear/optimal, a conversão só acontece quando a CPU lê ou escreve.
- DisplayTransfer: tiled<->linear, troca de formato, flip, redução 2x1 ou 2x2 (antialias).
- Estéreo: desenhar só o olho esquerdo é opção, não suposição.
- Resolução interna em múltiplos (1x, 2x, 3x). Escale viewport, scissor e cópias juntos.

## 3. Vértices
- Até 12 loaders, 16 atributos, tipos byte, ubyte, short, float; 1 a 4 componentes; padding e stride.
- Atributos fixos e permutação atributo -> registrador de entrada.
- Formato sem suporte como vertex buffer (consulte `vkGetPhysicalDeviceFormatProperties`): converter em compute ou NEON.
- Índices de 8 ou 16 bits (8 bits: VK_EXT/KHR_index_type_uint8 se houver, senão expandir).
- Primitivas: lista, strip, fan e modo geometry. Primitive restart segue o registrador próprio.

## 4. Shaders de vértice e geometria
- ISA: aritmética (add, mul, mad, dp3, dp4, dph, rcp, rsq, ex2, lg2, litp), comparação (cmp, sge, slt), movimento (mov, mova), fluxo (call, callc, callu, ifu, ifc, loop, jmpc, jmpu, breakc, end), GS (setemit, emit).
- Descritores de operando: swizzle, negação, máscara de destino. Endereçamento relativo a0.x, a0.y, aL.
- Uniforms: 96 float (chegam em float24 ou float32), 4 inteiros, 16 booleanos. Booleanos/inteiros podem virar specialization constants se medido.
- Saída: mapa de semânticas (posição, quaternion da normal, cor, texcoord0/1/2, texcoord0.w, view). Componente não escrito tem valor padrão: confirme na referência.
- Semântica numérica: 0 * inf = 0, comportamento de rcp/rsq/min/max com NaN. Use multiplicação segura onde a referência divergir.
- Fluxo com saltos: reconstruir em fluxo estruturado (ou laço com switch como fallback medido).
- DVLB/SHBIN presentes na ROM podem ser convertidos offline. Shaders em arquivos comprimidos ou gerados em runtime só aparecem na captura.
- Geometry shader PICA: preferir expansão em compute ou no vertex shader (vertex pulling). GS do Vulkan custa caro em tiler; use só com medição.

## 5. Raster e profundidade
- PICA usa z de clip em [-w, 0]; Vulkan usa [0, w]: converta no vertex shader.
- Profundidade final usa escala e offset (DEPTHMAP_SCALE/OFFSET).
- Modo Z-buffer: resolve no vértice/viewport. Modo **W-buffer** (DEPTHMAP_ENABLE=0): não é linear em espaço de tela, exige `gl_FragDepth`. Aplique só nesses draws, porque desliga o LRZ. Proibir gl_FragDepth sem exceção produz imagem errada.
- Plano de clip do usuário: `gl_ClipDistance` (feature shaderClipDistance).
- Culling e winding: conferir depois do flip de Y (viewport de altura negativa inverte a orientação aparente).
- Scissor "include" usa VkRect2D. Modo "exclude" não existe no Vulkan: discard no fragment ou dividir em retângulos.
- Regras de borda e centro de pixel: testar com triângulos adjacentes e sprites 2D 1:1.

## 6. Texturas
Decodificar o tile Morton 8x8 e inverter verticalmente conforme a origem.

| PICA | Vulkan / conversão |
|---|---|
| RGBA8, RGB8 | RGBA8 (reordenar bytes; expandir RGB) |
| RGB5A1, RGB565, RGBA4 | formatos PACK16, conferir ordem dos canais |
| IA8 | RG8 com swizzle RRRG |
| HILO8 | RG8 |
| I8 / A8 | R8 com swizzle RRR1 / 000R |
| IA4, I4, A4 | expandir para 8 bits |
| ETC1 | ETC2 RGB8 (reordenar os blocos de 64 bits e a ordem 2x2 dentro do tile) |
| ETC1A4 | decodificar para RGBA8, ou ETC2 RGB + R8 de alpha |

- Unidades 0 a 2 mais a procedural (3). Unidade 0: 2D, projetiva, cubo, sombra 2D/cubo. A unidade 2 pode usar texcoord1.
- Wrap: clamp, border (VK_EXT_custom_border_color), repeat, mirror.
- Filtros, mip nível mínimo/máximo, LOD bias.
- Invalidação: hash ou rastreio de escrita por página; flush de cache do jogo é só uma dica.

## 7. Textura procedural
Coordenadas, clamp, shift, ruído, tabelas (noise, color map, alpha map, cor e diferença), mips. Gerar no fragment shader com LUTs em buffer.

## 8. TEV (6 estágios)
- Fontes: cor primária, cor primária/secundária de fragmento, textura 0-3, buffer, constante, anterior.
- Operandos RGB e alpha (cor, 1-cor, alpha, r, g, b e inversos).
- Operações: replace, modulate, add, add signed, lerp, subtract, dot3 RGB, dot3 RGBA, mult-add, add-mult.
- Escala 1x/2x/4x, clamp por estágio, máscara de atualização do combiner buffer e sua cor inicial.
- Precisão é de 8 bits: arredonde onde a referência mostrar diferença.
- Não use um pipeline por valor de constante: constantes vão em UBO/push constant; só a estrutura entra na chave.

## 9. Iluminação por fragmento
- Até 8 luzes, direcionais ou pontuais, dois lados, atenuação por distância e spot.
- Normal vem como quaternion (tratar o sinal antes de interpolar); vetor view.
- LUTs D0, D1, FR, RR, RG, RB, SP, DA: 256 entradas com delta; entradas NH, VH, NV, LN, SP, CP; abs/signed e escala.
- Configurações de ambiente de luz (definem quais LUTs existem), fator geométrico, clamp highlights, fresnel.
- Bump: normal map e tangent map. Saídas primária e secundária.

## 10. Fog, sombra e gas
- Fog: LUT de 128 entradas indexada pela profundidade, cor, flip de z.
- Sombra: modo de operação de fragmento próprio que escreve profundidade/intensidade; amostragem com comparação e bias. Precisa ler e escrever o mesmo pixel: avalie blend MIN, rasterization order attachment access ou dynamic rendering local read, conforme o aparelho expuser.
- Gas: raro. Marque como não implementado até um jogo usar.

## 11. Saída
- Alpha test: `discard`/demote no shader (reduz early-Z/LRZ; só quando ativo).
- Stencil (D24S8): função, máscaras, referência, operações.
- Depth: 8 funções, escrita independente. Early depth do PICA: confirmar semântica antes de mapear.
- Blend: equações add, sub, reverse sub, min, max; fatores incluindo constante e alpha saturate.
- Logic op (16): feature `logicOp`; exclusivo com blend.
- Máscara de escrita RGBA. Formatos de cor RGBA8, RGB8, RGB5A1, RGB565, RGBA4; profundidade D16, D24, D24S8.

## 12. Cache de superfícies (a parte que mais quebra)
- Chave: endereço, largura, altura, stride, formato, tiled/linear, nível.
- Detectar sobreposição parcial, subretângulo e reinterpretação de formato (inclusive depth lido como cor), em compute.
- Controle de "quem está mais novo": GPU ou memória do jogo. Readback só quando a CPU realmente acessar.
- Render-to-texture sem cópia quando possível; se lê o alvo em que escreve, usar cópia ou feedback loop declarado, nunca leitura indefinida.
- Teto de memória e descarte LRU.
