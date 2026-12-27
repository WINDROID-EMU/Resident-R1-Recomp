# Resident Evil: Revelations (3DS Recomp) — Android

Projeto Android (Gradle + CMake + NDK) para execução nativa de **Resident Evil: Revelations (3DS)** em `arm64-v8a` com backend Vulkan/SDL3, menu de configurações em WebView, controles gráficos avançados e cheats verificados na ROM.

## Estrutura do Projeto

```text
.
├── android/                        # Projeto Android (abra esta pasta no Android Studio)
│   ├── app/                        # Módulo principal (:app), UI HTML, Java JNI e assets
│   ├── native/                     # CMakeLists.txt (runtime + libgamecode.a + Vulkan/SDL3)
│   ├── prebuilt/arm64-v8a/         # Código do jogo recompilado estaticamente (libgamecode.a)
│   ├── gradle/wrapper/             # Gradle Wrapper 8.12
│   ├── gradlew / gradlew.bat       # Scripts Gradle portáveis
│   ├── build_deps.sh               # Compila SDL3, FreeType e HarfBuzz para arm64-v8a
│   └── build_apk.sh                # Atalho local para assembleDebug
├── 3dsrecomp/                      # Runtime nativo, GPU Vulkan, áudio, kernel HLE e cheats
├── engine/                         # Documentação/headers da engenharia reversa (MT Framework)
└── .github/workflows/              # CI/CD GitHub Actions (build de APKs e Releases)
```

## Recursos Implementados

- **Aba Vídeo**: Resolução interna, Filtro de Textura, MSAA, Anisotropia, **FOV até 200°** (com proteção contra inversão de matriz), **Brilho (50%–150%)**, **LOD Bias / Nitidez de Texturas (`-2` a `+2`)**, **Neblina 3D (Fog)** e **VSync**.
- **Aba Cheats**: 12 cheats implementados com endereços e structs verificados em `code.bin` (`inf_ammo`, `no_reload`, `inf_health`, `god_mode`, `all_weapons`, `all_keys`, `inf_herbs`, `inf_grenades`, `inf_bp`, `inf_scanner`, `inf_oxygen`, `one_hit_kill`).

## Como Compilar Localmente

1. Pré-requisitos: Android SDK (API 35), NDK `27.2.12479018`, CMake `3.22.1`, Ninja e JDK 17.
2. Compile as dependências nativas (uma única vez):
   ```bash
   ./android/build_deps.sh
   ```
3. Gere o APK usando o Gradle Wrapper ou abra a pasta `android/` no **Android Studio**:
   ```bash
   cd android
   ./gradlew assembleDebug
   # ou para release:
   ./gradlew assembleRelease
   ```
4. Instale via ADB:
   ```bash
   adb install -r android/app/build/outputs/apk/debug/app-debug.apk
   ```

## GitHub Actions & Releases

O workflow [.github/workflows/android-release.yml](.github/workflows/android-release.yml) compila automaticamente os APKs `debug` e `release` a cada `push` em `main`/`master` e publica uma **GitHub Release** ao enviar uma tag `v*` (ex.: `v1.0.0`) ou disparar manualmente via `workflow_dispatch`.
