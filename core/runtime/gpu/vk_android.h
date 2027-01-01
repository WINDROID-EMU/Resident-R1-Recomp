// Android Vulkan loader (runtime/gpu/vk_android.cpp): opens a Vulkan driver through AdrenoTools (custom driver from
// the app's internal files/drivers/vulkan.adreno.so, or the system libvulkan.so) and returns its vkGetInstanceProcAddr
// for volk.
#pragma once

void *vk_android_get_instance_proc_addr();
