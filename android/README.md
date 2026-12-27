# Resident Evil Revelations — recompilação estática para Android

Este diretório contém o projeto Android que junta:

- o **runtime do 3dsrecomp** (`3dsrecomp/runtime/`) adaptado para Android;
- o **código C do jogo recompilado estaticamente** (`3dsrecomp/generated/rev/`), compilado no aparelho via
  Termux/adb e arquivado em `android/prebuilt/arm64-v8a/libgamecode.a`;
- o **backend Vulkan** do runtime carregado por **AdrenoTools** (`libadrenotools` + `liblinkernsbypass` +
  hooks `libmain_hook.so` / `libhook_impl.so` / `libfile_redirect_hook.so` / `libgsl_alloc_hook.so`), com
  `volk` para os ponteiros de função Vulkan e `shaderc` (`libshaderc.a`, compilado do NDK) para compilar os
  shaders GLSL do runtime no próprio aparelho;
- **SDL3 3.4.22** (janela, entrada, áudio, gamepad e renderização OpenGL ES), **FreeType 2.13.3** e
  **HarfBuzz 10.1.0** para o texto dos overlays.

Pacote: `org.recomp3ds.rev` — ABI `arm64-v8a`, `minSdk 28`, `targetSdk 35`.

## Estado atual

- Extração da ROM (`3dsrecomp/data/rev/`): `exheader.bin`, `code.bin`, `info.json`, `exefs/` e
  `romfs.bin` (≈ 3,2 GB).
- Recompilação estática (`cd 3dsrecomp && sh tools/regen.sh data/rev rev`): 142 arquivos `code_*.c` +
  `table.c` + `guest.h` em `3dsrecomp/generated/rev/` (50.326 funções, 2.163.979 instruções).
- Compilação no aparelho (moto g(100), Android 12, Termux, clang 21.1.8 aarch64):
  `$HOME/rev_recomp/build-rev-arm64/libgamecode.a` (62 MB), copiado para
  `android/prebuilt/arm64-v8a/libgamecode.a` (SHA-256
  `f0dd67f16c8193bf84e5995c0c2b2d7da645cb207ea808f90956f17a4acc98dd`). O Makefile usado está em
  `work/push/Makefile`.
- APK de debug gerado em `android/app/build/outputs/apk/debug/app-debug.apk` (≈ 23 MB).

## Estrutura

```
android/
  settings.gradle, build.gradle, gradle.properties, local.properties
  build_deps.sh          # compila SDL3 (shared), FreeType e HarfBuzz (static) com o NDK
  build_apk.sh           # roda o Gradle 8.12 + AGP 8.7.3 -> app-debug.apk
  push_game.sh           # envia os dados do jogo para /sdcard/Android/data/org.recomp3ds.rev/files/game
  push_driver.sh         # instala um vulkan.adreno.so (Turnip) para o AdrenoTools
  prebuilt/arm64-v8a/libgamecode.a   # código do jogo compilado no aparelho (Termux)
  external/              # SDL, volk, vulkan-headers, libadrenotools, freetype, harfbuzz, shaderc
  external/shaderc-prebuilt/arm64-v8a/libshaderc.a  # shaderc compilado com o NDK (libshaderc_combined)
  native/CMakeLists.txt  # runtime + libgamecode.a + volk + AdrenoTools + SDL3 + FreeType/HarfBuzz -> libmain.so
  app/src/main/java/org/recomp3ds/rev/RevActivity.java  # SDLActivity: libSDL3.so, libmain.so (SDL_main)
  app/src/main/java/...  # (SDLActivity e classes Java do SDL3 vêm de external/SDL via sourceSets)
```

### Como o app executa o jogo

1. `RevActivity` (Java) estende `SDLActivity` do SDL3 e carrega `libSDL3.so` e `libmain.so`; o SDL chama
   `SDL_main` (o `main()` de `3dsrecomp/runtime/main.cpp`, renomeado por `SDL3/SDL_main.h`).
2. `main.cpp` no Android:
   - dados do jogo: `/sdcard/Android/data/org.recomp3ds.rev/files/game` (externo; `RECOMP_GAME_DIR`
     sobrescreve), com fallback para `files/game` interno;
   - saves/config/logs: `files/3dsrecomp/000400000009ff00/` no armazenamento interno;
   - log também vai para o logcat com a tag `rev_recomp`.
3. A janela é criada com `SDL_WINDOW_OPENGL` e o renderer é `opengles2` (fallback `software`). A
   apresentação na tela é feita pela CPU (o runtime copia os framebuffers para texturas do SDL), então o
   SDL **não** carrega `libvulkan.so` do sistema — o único Vulkan em uso é o do backend do runtime.
4. `runtime/gpu/vulkan.cpp` usa `volk` (`VK_NO_PROTOTYPES`) e carrega o driver por
   `runtime/gpu/vk_android.cpp` → `adrenotools_open_libvulkan`:
   - se existir `vulkan.adreno.so` em `files/drivers/` (ou for copiado de
     `Android/data/org.recomp3ds.rev/files/drivers/` para `files/drivers/` na inicialização), abre com
     `ADRENOTOOLS_DRIVER_CUSTOM`;
   - senão tenta o `libvulkan.so` do sistema pelos hooks do AdrenoTools, com fallback para `dlopen`.
   - `hookLibDir` = `ApplicationInfo.nativeLibraryDir`; por isso o APK usa `useLegacyPackaging = true` e
     `extractNativeLibs = true`, e os hooks vão em `lib/arm64-v8a/`.
   - se o driver não for Vulkan 1.3 ou não tiver os recursos exigidos (`VK_KHR_push_descriptor`,
     dynamicRendering, synchronization2, timelineSemaphore, storageBuffer8BitAccess, depthClamp,
     shaderClipDistance, D32S8), o runtime cai no renderizador por software.
5. Texto dos overlays: `runtime/text_android.cpp` (FreeType + HarfBuzz) usa as fontes do sistema
   (`/system/fonts/Roboto-Regular.ttf`, `DroidSans-Bold.ttf`, `NotoSansCJK-Regular.ttc`, ...).
6. Saves na nuvem: `runtime/cloud_none.cpp` (sem libcurl no Android).

## Compilar

Pré-requisitos no host (já presentes nesta máquina):
- Android SDK em `/home/studio64/Android/Sdk` (plataforma 35, build-tools 34/35, CMake 3.22.1);
- NDK `27.2.12479018`; JDK 17; Gradle 8.12 em cache (`~/.gradle/wrapper/dists/gradle-8.12-bin/...`).

```bash
cd "/media/studio64/13ACC57855F53B9A/REVELATION 1 RECOMP"
./android/build_deps.sh      # SDL3/FreeType/HarfBuzz -> android/build/deps/prefix (só uma vez)
./android/build_apk.sh       # Gradle + CMake/NDK -> android/app/build/outputs/apk/debug/app-debug.apk
```

O `libgamecode.a` já está em `android/prebuilt/arm64-v8a/`. Para recompilá-lo no aparelho: o projeto
`$HOME/rev_recomp` no Termux (via `run-as com.termux`) tem `generated/rev`, `runtime` e `Makefile`; rode
`make -j4 -f Makefile` e copie `build-rev-arm64/libgamecode.a` de volta (foi o que gerou o arquivo em
`android/prebuilt/arm64-v8a/`).

## Instalar e rodar no aparelho

```bash
adb install -r android/app/build/outputs/apk/debug/app-debug.apk
./android/push_game.sh                 # envia ~3,2 GB para /sdcard/Android/data/org.recomp3ds.rev/files/game
adb shell am force-stop org.recomp3ds.rev
adb shell am start -n org.recomp3ds.rev/.RevActivity
adb logcat -s rev_recomp SDL AndroidRuntime DEBUG libc
```

Log do runtime: `/data/user/0/org.recomp3ds.rev/files/3dsrecomp/000400000009ff00/log.txt` (via
`adb shell run-as org.recomp3ds.rev cat files/3dsrecomp/000400000009ff00/log.txt` no build debug).

### Driver Vulkan personalizado (AdrenoTools)

```bash
./android/push_driver.sh /caminho/para/vulkan.adreno.so   # Mesa Turnip, soname vulkan.adreno.so
adb shell am force-stop org.recomp3ds.rev
adb shell am start -n org.recomp3ds.rev/.RevActivity
```

O script envia para `Android/data/org.recomp3ds.rev/files/drivers/vulkan.adreno.so` e, no build debug,
também copia via `run-as` para `files/drivers/vulkan.adreno.so`. Na próxima execução o runtime usa
`ADRENOTOOLS_DRIVER_CUSTOM`. Sem o arquivo, usa o driver Vulkan do sistema via AdrenoTools (ou o
renderizador por software, se o driver não atender aos requisitos).

## Alterações no runtime (`3dsrecomp/runtime/`)

- `main.cpp`: descoberta dos dados no Android, `SDL_main.h`.
- `platform.h`, `platform_posix.cpp`: `exe_path()` vazio, `app_data_dir()` interno, `device_name()`,
  `restart_app()`/`finish_app()` via JNI, sem `execinfo`/`backtrace`.
- `frontend.cpp`: sem Vulkan do SDL no Android; janela fullscreen OpenGL ES; renderer `opengles2`;
  reinício via `restart_app()`.
- `touch.cpp`: touch habilitado por padrão no Android.
- `core.cpp`: log/fatal também no logcat; recompilação dinâmica desligada no Android.
- `watch.cpp`: sem `execinfo`.
- `profile.cpp`, `gpu/hwshared.cpp`: usos de `RECOMP_SOURCE_DIR` protegidos por `#ifdef` (os dados
  opcionais ficam em `g_game.dir`).
- `gpu/vulkan.cpp`: `volk` + VMA com funções dinâmicas; `volkInitializeCustom` com AdrenoTools;
  `volkLoadInstance` / `volkLoadDevice`.
- Novos: `cloud_none.cpp`, `text_android.cpp`, `gpu/vk_android.{h,cpp}`.

## Limitações conhecidas

- O renderizador por software é o fallback se não houver um driver Vulkan 1.3 compatível; para desempenho
  real use um driver Turnip (`vulkan.adreno.so`) para Adreno 650 via `push_driver.sh`.
- Sem saves na nuvem, sem decodificação AAC por hardware/FFmpeg (stub `aac_none.cpp`), sem segunda janela
  (split screen) no Android.
- 18 instruções indefinidas (15 `udf`, 3 branches fora do texto) foram reportadas na recompilação; se o
  jogo atingir uma delas, o runtime registra em `missing_functions.txt`/fatal no log.
