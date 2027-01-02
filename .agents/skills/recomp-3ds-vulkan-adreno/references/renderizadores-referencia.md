# Renderizadores Vulkan consolidados

Ano = primeiro arquivo Vulkan no histórico do repositório. Caminhos e licenças conferidos em 02/01/2027 no commit indicado.

Antes de implementar um subsistema, leia o arquivo correspondente, anote a decisão (o que foi aproveitado, o que não, por quê) e só então escreva. Baixe só o necessário:
`git clone --filter=blob:none https://github.com/<repo> && git checkout <commit>`

| Projeto | Vulkan desde | Commit | Licença | Papel |
|---|---|---|---|---|
| hrydgard/ppsspp | 2015 | 2e97ea119 | GPLv2+ | principal para GPU mobile em tiles |
| dolphin-emu/dolphin | 2016 | c0e9ed325a | GPLv2+ | principal para TEV, ubershader e stutter |
| Themaister/Granite | 2017 | efc0d336 | MIT | engine Vulkan: base de backend |
| doitsujin/dxvk | 2017 | d416e9ca | zlib | pipelines, barreiras, memória |
| PCSX2/pcsx2 | 2021 | a7fd3ea23 | GPLv3 | feedback de framebuffer e blend difícil |
| azahar-emu/azahar | 2023 | 084f9891f | GPL | o único da lista que trata PICA200 |

O Azahar é o mais novo em Vulkan: use para **semântica PICA200**. Para arquitetura, desempenho e robustez, priorize os outros.

## Por subsistema (F = fase)

| Assunto | Onde estudar |
|---|---|
| F1 carga, instância, device | ppsspp `Common/GPU/Vulkan/VulkanLoader.cpp`, `VulkanContext.cpp`; Granite `vulkan/device.cpp` |
| F1 Turnip/libadrenotools no Android | azahar `externals/libadrenotools`, `src/android/app/src/main/res/layout/fragment_driver_manager.xml` |
| F1 quadro, swapchain | ppsspp `VulkanFrameData.cpp`, `VulkanRenderManager.cpp`; dolphin `Source/Core/VideoBackends/Vulkan/VKSwapChain.cpp`, `CommandBufferManager.cpp` |
| F2 apresentação, rotação, escala | ppsspp `GPU/Common/PresentationCommon.cpp` |
| F3 vértices e streaming | dolphin `VKVertexManager.cpp`, `VKStreamBuffer.cpp`; azahar `src/video_core/renderer_vulkan/vk_stream_buffer.cpp` |
| F3-F5 shaders PICA em SPIR-V | azahar `src/video_core/shader/generator/spv_fs_shader_gen.cpp`, `glsl_fs_shader_gen.cpp` |
| F4 cache de texturas | dolphin `Source/Core/VideoCommon/TextureCacheBase.cpp`; ppsspp `GPU/Common/TextureCacheCommon.cpp` |
| F6 estado fixo | azahar `renderer_vulkan/pica_to_vk.h`; ppsspp `GPU/Vulkan/StateMappingVulkan.cpp` |
| F8 framebuffers e aliasing | ppsspp `GPU/Common/FramebufferManagerCommon.cpp`; azahar `vk_texture_runtime.cpp`, `vk_rasterizer_cache.cpp` |
| F8 leitura do próprio alvo | pcsx2 `pcsx2/GS/Renderers/Vulkan/GSDeviceVK.cpp` |
| F9 ubershader e compilação em fundo | dolphin `VideoCommon/UberShaderPixel.cpp`, `AsyncShaderCompiler.cpp`, `ShaderCache.cpp` |
| F9 pipeline library e cache | dxvk `src/dxvk/dxvk_graphics.cpp`, `dxvk_pipemanager.cpp`, `dxvk_shader_cache.cpp`; azahar `vk_pipeline_cache.cpp`, `vk_shader_disk_cache.cpp` |
| F10 render passes em tiler | ppsspp `VulkanQueueRunner.cpp`, `VulkanRenderManager.cpp`; Granite `vulkan/render_pass.cpp` |
| Barreiras e memória | dxvk `dxvk_barrier.cpp`, `dxvk_memory.cpp`; ppsspp `VulkanBarrier.cpp`, `VulkanMemory.cpp` |

## Cuidados
- Nada aqui foi escrito para "3DS no Turnip": confira cada técnica no aparelho. Caminhos feitos para GPU de desktop (PCSX2, DXVK) podem custar caro em tiler.
- Copiar código GPL torna o projeto GPL. MIT e zlib permitem reuso mantendo os avisos.
- Clean room: quem lê o código GPL não escreve a implementação; produz uma especificação de comportamento para quem escreve.
