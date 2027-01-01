<div align="center">
  <img src="app/src/main/res/drawable-nodpi/ic_launcher_art.jpg" alt="RE Revelations Android Icon" width="140" style="border-radius: 24px;" />
  <h1>Resident Evil: Revelations — 3DS Recomp (Android)</h1>
  <p>
    Execução nativa de <strong>Resident Evil: Revelations (3DS)</strong> em <code>arm64-v8a</code> para Android, com backend Vulkan/SDL3, AdrenoTools, menu de configurações em WebView, controles gráficos avançados e cheats verificados na ROM.
  </p>
</div>

---

## Estrutura do Projeto

```text
.
├── app/                        # Módulo principal (:app), UI HTML/WebView, Java JNI, ícones e assets
├── core/                       # Core do runtime 3dsrecomp (CPU, GPU Vulkan, áudio, kernel HLE, cheats)
│   ├── runtime/                # Fontes C++ do runtime
│   └── third_party/            # Bibliotecas do core (VMA, xxhash)
├── native/                     # CMakeLists.txt do app (liga rev_core + libgamecode.a + Vulkan/SDL3)
├── prebuilt/arm64-v8a/         # Código do jogo recompilado estaticamente (libgamecode.a)
├── gradle/wrapper/             # Gradle Wrapper 8.12
├── gradlew / gradlew.bat       # Scripts Gradle portáveis
├── build_deps.sh               # Compila SDL3, FreeType e HarfBuzz para arm64-v8a
├── build_apk.sh                # Atalho local para assembleDebug
├── push_game.sh                # Envia os dados extraídos do jogo (data/) via ADB
├── push_driver.sh              # Instala um driver Vulkan customizado (Turnip) via ADB
└── .github/workflows/          # CI/CD GitHub Actions (build de APKs e Releases)
```

---

## Recursos Implementados

- **Aba Vídeo:** Resolução interna, Filtro de Textura, MSAA, Anisotropia, **FOV até 200°** (com proteção contra inversão de matriz), **Brilho (50%–150%)**, **LOD Bias / Nitidez de Texturas (`-2` a `+2`)**, **Neblina 3D (Fog)** e **VSync**.
- **Aba Cheats:** 12 cheats implementados com endereços e structs verificados em `code.bin` (`inf_ammo`, `no_reload`, `inf_health`, `god_mode`, `all_weapons`, `all_keys`, `inf_herbs`, `inf_grenades`, `inf_bp`, `inf_scanner`, `inf_oxygen`, `one_hit_kill`).
- **AdrenoTools:** Suporte a driver Vulkan customizado (`vulkan.adreno.so` / Mesa Turnip) via `push_driver.sh`.

---

## Como Compilar Localmente

### Pré-requisitos
- Android SDK (API 35)
- NDK `27.2.12479018`
- CMake `3.22.1`, Ninja e JDK 17

### Passos
1. Compile as dependências nativas (`SDL3`, `FreeType`, `HarfBuzz`) uma única vez:
   ```bash
   ./build_deps.sh
   ```
2. Gere o APK usando o Gradle Wrapper (ou abra a pasta raiz no **Android Studio**):
   ```bash
   ./gradlew assembleDebug
   # ou para release:
   ./gradlew assembleRelease
   ```
3. Instale no aparelho via ADB e envie os dados do jogo (`data/`):
   ```bash
   adb install -r app/build/outputs/apk/debug/app-debug.apk
   ./push_game.sh
   ```

---

## GitHub Actions & Releases

O workflow [.github/workflows/android-release.yml](.github/workflows/android-release.yml) compila automaticamente os APKs `debug` e `release` a cada `push` em `main`/`master` e publica uma **GitHub Release** ao enviar uma tag `v*` (ex.: `v1.0.0`) ou disparar manualmente via `workflow_dispatch`.
