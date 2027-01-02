// Native Vulkan 1.3 HwBackend entry point (selected via GPU_BACKEND=vk_native).
#pragma once

#include "gpu/pica.h"

namespace vk_native {

class VulkanPipelineCache;

// Returns the HwBackend implementation powered by vk_native (Vulkan 1.3 dynamic rendering,
// synchronization2, VMA, shaderc SPIR-V).
const gpu::HwBackend *vk_native_backend();

// Exposes the active pipeline cache for offline/test SPIR-V validation (spirv-val).
VulkanPipelineCache *active_pipeline_cache();

}  // namespace vk_native
