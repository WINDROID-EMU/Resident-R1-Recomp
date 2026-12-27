# Reverse-Engineered Engine Notes (RE: Revelations 3DS / MT Framework)

Esta pasta reúne os endereços, estruturas, offsets e ganchos verificados a partir de `3dsrecomp/data/rev/code.bin` e do código recompilado em `3dsrecomp/generated/rev/`.

- **`mt_framework_rev.h`**: Mapa consolidado de singletons globais, funções gráficas (`MakePerspectiveMatrix`, `SetFogEnable`) e estruturas de gameplay (`uPlayer`, `uEnemy`, `cItemPack`, `sCoopManager`, `sItemBox`, `sUnit`).

## Camada Gráfica (Jogo + Backend Vulkan/SDL3)
1. **Projeção / FOV (`0x0079c324`)**: `nMath::MakePerspectiveMatrix` recebe `fovy_rad` em `S2`; o hook `cheats_on_perspective` em `3dsrecomp/generated/rev/code_00079.c` escala o FOV com clamp em `178°` para evitar inversão da matriz.
2. **Neblina / Fog (`0x0075b35c`)**: `cFog` lê `mFogEnable` (`+0x92`) e chama `f_0075b35c(ctx, pass, enable)`; o hook `cheats_on_fog` em `3dsrecomp/generated/rev/code_00075.c` permite ativar/desativar a neblina 3D em tempo real.
3. **Mipmap LOD Bias (Nitidez) (`3dsrecomp/runtime/gpu/vulkan.cpp`)**: `VkSamplerCreateInfo::mipLodBias` controla o viés de mipmap das texturas em tempo real (`-2` ultra nítido até `+2` suave).
4. **Brilho e VSync (`3dsrecomp/runtime/frontend.cpp`)**: `SDL_SetTextureColorModFloat` ajusta o brilho final da tela (`50%..150%`) e `SDL_SetRenderVSync` alterna o VSync.
