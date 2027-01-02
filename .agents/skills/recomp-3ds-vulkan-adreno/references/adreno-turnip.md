# Adreno 6xx + Turnip + Android

Fontes: docs.mesa3d.org (freedreno/Turnip), código `src/freedreno` do Mesa, github.com/bylaws/libadrenotools, especificação Vulkan.

## Carga do driver
- Turnip não vem no Android. Carregar com libadrenotools (`adrenotools_open_libvulkan`): Android 9+, arm64. O build precisa usar o backend KGSL.
- O app usa os ponteiros obtidos desse handle (volk ou dispatch próprio). Linkar direto com libvulkan.so carrega o driver do sistema sem avisar.
- Prove no log: `VkPhysicalDeviceDriverProperties.driverID == VK_DRIVER_ID_MESA_TURNIP`, driverName, driverInfo, apiVersion.
- Se a carga falhar, voltar ao driver do sistema e informar. Guardar marcador de boot para não entrar em loop de crash.
- Versão do Mesa fixada, com hash, origem e licença. Builds não oficiais trazem patches: anote qual.

## Base Vulkan 1.3
Obrigatórios no core: dynamic rendering, synchronization2, extended dynamic state 1/2, maintenance4.
Consultar em runtime antes de usar (nunca presumir por GPU):
- features: textureCompressionETC2, logicOp, shaderClipDistance, fragmentStoresAndAtomics, samplerAnisotropy
- extensões: push_descriptor, extended_dynamic_state3, vertex_input_dynamic_state, custom_border_color, graphics_pipeline_library, dynamic_rendering_local_read, rasterization_order_attachment_access, attachment_feedback_loop_layout, index_type_uint8
Gere um `capabilities.json` por aparelho e teste os caminhos de fallback.

Turnip é um driver Vulkan 1.3+ para a família 6xx, mas a610/a618/a619, a630, a640, a650 e a660 diferem em GMEM e desempenho. Teste pelo menos um modelo fraco e um forte.

## Tiler (GMEM) e banda
- Um render pass por alvo, o mais longo possível. Trocar de alvo ou inserir barreira no meio custa um resolve.
- loadOp CLEAR quando o MemoryFill cobre o alvo; DONT_CARE só se provado que tudo é sobrescrito.
- storeOp DONT_CARE em depth **apenas** se o jogo não ler depois (o cache de superfícies decide).
- Depth lazily allocated/transient só quando nunca for persistido.
- Deixe o autotune decidir entre GMEM e sysmem; meça antes de forçar.

## LRZ e early-Z
Perde eficiência com: escrita de gl_FragDepth, efeitos colaterais no fragment shader, discard com escrita de depth, mudança de direção da comparação de profundidade, certos blends. Confirme com `TU_DEBUG=perf` (o driver informa o motivo) e não reordene draws translúcidos.

## Shaders e pipelines
- Compilar GLSL/HLSL para SPIR-V offline; `spirv-val` em todos.
- Posição sempre em precisão total. `mediump` só em cor, depois de diff.
- Fallback sem travar: ubershader do fragment (TEV + luz lidos de UBO) enquanto o especializado compila em thread de fundo, ou graphics_pipeline_library se houver.
- VkPipelineCache em disco, validado por UUID, versão do driver e hash; gravar de forma atômica e ao pausar o app. Cache de um aparelho não vale em outro.
- Chave de pipeline só com o que muda código ou estado fixo; o resto é dinâmico.

## Sincronização e quadro
- 2 ou 3 frames em voo, timeline semaphore, ring buffers para vértices, uniforms e LUTs.
- Nada de vkDeviceWaitIdle no quadro.
- O jogo roda na cadência dele (30 ou 60); apresentação com frame pacing, FIFO.
- Tratar perda de surface, rotação, background e VK_ERROR_DEVICE_LOST.
- `preTransform` da swapchain: tratar a rotação no app evita uma passada extra do compositor.

## Depuração (TU_DEBUG, definir antes de carregar o driver)
| Sintoma | Testar | Se resolver |
|---|---|---|
| lixo ou blocos na tela | `sysmem` / `gmem` | load/store ou barreira errada |
| geometria sumindo | `nolrz`, `nobin` | estado de depth ou binning |
| corrupção em textura/alvo | `noubwc` | usage/formato/aliasing |
| falha intermitente | `flushall`, `syncdraw` | falta sincronização |
Opção de depuração que "resolve" aponta a causa; não é a correção. Rode a validação Vulkan com synchronization validation.

Também úteis: RenderDoc, Android GPU Inspector (com o driver do sistema), devcoredump e captura de command stream (exigem root).
