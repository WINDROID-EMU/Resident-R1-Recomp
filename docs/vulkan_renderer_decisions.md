# Vulkan Renderer Architectural & Reference Decisions

This document records the architectural decisions and reference studies for the native Vulkan 1.3 renderer (`core/runtime/vk_native/` and `core/runtime/pica_state/`), targeting Android Adreno 6xx with Mesa Turnip.

## Licensing & Clean-Room Policy

- **Granite** (`Themaister/Granite`, commit `efc0d336`): **MIT** — architecture patterns for device/context lifecycle and swapchain/timeline synchronization may be studied and adapted with notice.
- **volk** (`zeux/volk`, `external/volk/`): **MIT** — used directly for `VK_NO_PROTOTYPES` function pointer dispatch.
- **libadrenotools** (`bylaws/libadrenotools`, `external/libadrenotools/`): **BSD-2-Clause** — used directly on Android to load custom Mesa Turnip (`vulkan.adreno.so`) via `adrenotools_open_libvulkan`.
- **PPSSPP** (`hrydgard/ppsspp`, commit `2e97ea119`): **GPLv2+** — studied for mobile tiler best practices (`VulkanLoader.cpp`, `VulkanContext.cpp`, `VulkanFrameData.cpp`). No GPL code copied.
- **Azahar** (`azahar-emu/azahar`, commit `084f9891f`): **GPL** — studied as a black-box reference for AdrenoTools Android driver manager UX (`externals/libadrenotools`, `fragment_driver_manager.xml`) and PICA200 semantics. No GPL code copied.

---

## Phase F0: Decoupled PICA State Boundary (`core/runtime/pica_state/pica_state.h`)

- **Decision**: `pica_state.h` defines `pica::DrawState` and sub-structs (`ViewportState`, `ScissorState`, `RasterizerState`, `DepthStencilState`, `BlendState`, `AlphaTestState`, `FramebufferTargetState`, `TevStageState`, `FogState`, `TextureUnitState`) with **zero Vulkan, SDL, or Android headers**.
- **Rationale**: Keeps the GSP/GX boundary and PICA200 command decoder testable on PC and independent of the graphics backend.
- **Pipeline Key Separation**: `DrawState::pipeline_key_hash()` hashes only shader hashes, render target formats, blend/logic-op, color mask, alpha test, TEV, and fog mode. Dynamic Vulkan 1.3 state (viewport, scissor, cull mode, depth/stencil ops, blend constants, stencil ref) is excluded to minimize pipeline permutations on Adreno/Turnip.

---

## Phase F1: Turnip Driver Loader, Vulkan 1.3 Context & Swapchain (`core/runtime/vk_native/`)

### 1. Driver Loader & Boot-Loop Crash Guard (`vk_driver.h` / `vk_driver.cpp`)
- **Reference Studied**: `ppsspp` (`Common/GPU/Vulkan/VulkanLoader.cpp`), `azahar` (`externals/libadrenotools`), and existing `core/runtime/gpu/vk_android.cpp`.
- **Decisions**:
  - Load `vulkan.adreno.so` through `adrenotools_open_libvulkan` with `ADRENOTOOLS_DRIVER_CUSTOM` (copied from external storage to `<internal>/drivers/`, since Android forbids `dlopen` from shared storage) and initialize `volk` via `volkInitializeCustom`.
  - **Boot-Loop Crash Guard**: Write `<internal>/vk_boot_marker` before driver/device initialization and remove it via `clear_boot_marker()` only after `VulkanContext::init()` succeeds. If `vk_boot_marker` is present on startup, skip the custom driver and fall back to system `libvulkan.so` with a warning log.
  - **Driver Provenance**: Query `VkPhysicalDeviceDriverProperties` (`VK_DRIVER_ID_MESA_TURNIP`, `driverName`, `driverInfo`, `apiVersion`).
  - **Pinned Turnip Build** (`external/turnip-prebuilt/meta.json`):
    - Name: `Mesa Turnip driver v26.0.0 - R8`
    - Author: `KIMCHI` ("Compiled from Source + unsupported gpu hacks")
    - Driver Version: `Vulkan 1.4.335`, `minApi: 27`

### 2. Vulkan 1.3 Context & Capabilities (`vk_context.h` / `vk_context.cpp`)
- **Reference Studied**: `Granite` (`vulkan/device.cpp`), `ppsspp` (`VulkanContext.cpp`).
- **Decisions**:
  - Require Vulkan 1.3 instance/device API (`VK_API_VERSION_1_3`) and mandatory core features: `dynamicRendering`, `synchronization2`, `maintenance4`, `timelineSemaphore` (plus `extendedDynamicState` / `extendedDynamicState2`).
  - Enable `VK_LAYER_KHRONOS_validation` + `VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT` when `REV_VK_VALIDATION=1` or `ContextConfig::enable_validation` is set.
  - Runtime-query optional features (`textureCompressionETC2`, `logicOp`, `shaderClipDistance`, `fragmentStoresAndAtomics`, `samplerAnisotropy`) and optional extensions (`VK_KHR_push_descriptor`, `VK_EXT_extended_dynamic_state3`, `VK_EXT_vertex_input_dynamic_state`, `VK_EXT_custom_border_color`, `VK_EXT_graphics_pipeline_library`, `VK_KHR_dynamic_rendering_local_read`, `VK_EXT_rasterization_order_attachment_access`, `VK_EXT_attachment_feedback_loop_layout`, `VK_EXT_index_type_uint8`).
  - Export per-device `capabilities.json` atomically (`write_capabilities_json`) for diagnostics and fallback verification.

### 3. Swapchain & Frame Synchronization (`vk_swapchain.h` / `vk_swapchain.cpp`)
- **Reference Studied**: `ppsspp` (`VulkanFrameData.cpp`, `VulkanRenderManager.cpp`), `Granite` (`vulkan/wsi.cpp` / `device.cpp`).
- **Decisions**:
  - **Frame Pacing**: Always use `VK_PRESENT_MODE_FIFO_KHR` for deterministic 30/60 Hz 3DS pacing.
  - **preTransform**: Preserve `VkSurfaceCapabilitiesKHR::currentTransform` in `VkSwapchainCreateInfoKHR::preTransform` and expose `rotation_degrees()` so the app handles screen rotation instead of triggering an extra Android compositor pass.
  - **Frames in Flight & Timeline Semaphore**: Support 2–3 frames in flight (default 3) synchronized with a `VK_SEMAPHORE_TYPE_TIMELINE` semaphore and `vkQueueSubmit2`. **Zero `vkDeviceWaitIdle` calls** in the normal frame loop (`begin_frame()` waits only on the reused slot's timeline value via `vkWaitSemaphores`).
  - **Lifecycle & Errors**: Handle `VK_ERROR_OUT_OF_DATE_KHR`, `VK_SUBOPTIMAL_KHR`, `VK_ERROR_DEVICE_LOST`, and Android pause/resume via `on_surface_lost()` / `on_surface_created()`.
