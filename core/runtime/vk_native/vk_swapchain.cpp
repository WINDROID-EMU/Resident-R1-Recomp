#include "vk_swapchain.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>

namespace vk_native {

namespace {

void default_log(const char *level, const char *msg) {
    std::fprintf(stderr, "[vk_swapchain][%s] %s\n", level, msg);
}

void emit_log(LogCallback cb, const char *level, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    (cb ? cb : default_log)(level, buf);
}

}  // namespace

int surface_transform_to_degrees(VkSurfaceTransformFlagBitsKHR transform) noexcept {
    switch (transform) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR:
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_90_BIT_KHR:
            return 90;
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR:
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_180_BIT_KHR:
            return 180;
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR:
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_270_BIT_KHR:
            return 270;
        default:
            return 0;
    }
}

VulkanSwapchain::~VulkanSwapchain() {
    shutdown();
}

bool VulkanSwapchain::init(const VulkanContext *ctx,
                           VkSurfaceKHR surface,
                           uint32_t width,
                           uint32_t height,
                           uint32_t frames_in_flight,
                           LogCallback log_cb) {
    shutdown();
    if (!ctx || !ctx->is_valid()) return false;

    ctx_ = ctx;
    surface_ = surface;
    log_cb_ = log_cb;
    frames_in_flight_ = std::clamp(frames_in_flight, kMinFramesInFlight, kMaxFramesInFlight);
    device_lost_ = false;

    if (!create_sync_objects()) {
        shutdown();
        return false;
    }

    if (surface_ != VK_NULL_HANDLE && width > 0 && height > 0) {
        if (!create_swapchain_internal(width, height)) {
            shutdown();
            return false;
        }
    }
    return true;
}

void VulkanSwapchain::shutdown() {
    if (ctx_ && ctx_->is_valid()) {
        wait_idle();
        destroy_swapchain_only();
        destroy_sync_objects();
    }
    ctx_ = nullptr;
    surface_ = VK_NULL_HANDLE;
    current_slot_ = 0;
    timeline_counter_ = 0;
    suboptimal_ = false;
    device_lost_ = false;
}

bool VulkanSwapchain::create_sync_objects() {
    VkDevice dev = ctx_->device();

    VkSemaphoreTypeCreateInfo timeline_ci{};
    timeline_ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    timeline_ci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    timeline_ci.initialValue = 0;

    VkSemaphoreCreateInfo sem_ci{};
    sem_ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    sem_ci.pNext = &timeline_ci;

    if (vkCreateSemaphore(dev, &sem_ci, nullptr, &timeline_sem_) != VK_SUCCESS) {
        emit_log(log_cb_, "ERROR", "Failed to create timeline semaphore");
        return false;
    }

    VkSemaphoreCreateInfo bin_ci{};
    bin_ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    for (uint32_t i = 0; i < frames_in_flight_; ++i) {
        VkCommandPoolCreateInfo pci{};
        pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pci.queueFamilyIndex = ctx_->graphics_queue_family();
        if (vkCreateCommandPool(dev, &pci, nullptr, &slots_[i].cmd_pool) != VK_SUCCESS) {
            emit_log(log_cb_, "ERROR", "Failed to create frame command pool %u", i);
            return false;
        }

        VkCommandBufferAllocateInfo aci{};
        aci.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        aci.commandPool = slots_[i].cmd_pool;
        aci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        aci.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(dev, &aci, &slots_[i].cmd) != VK_SUCCESS) {
            emit_log(log_cb_, "ERROR", "Failed to allocate frame command buffer %u", i);
            return false;
        }

        if (vkCreateSemaphore(dev, &bin_ci, nullptr, &slots_[i].image_available_sem) != VK_SUCCESS) {
            emit_log(log_cb_, "ERROR", "Failed to create image_available semaphore %u", i);
            return false;
        }
        slots_[i].timeline_value = 0;
    }

    return true;
}

void VulkanSwapchain::destroy_sync_objects() {
    VkDevice dev = ctx_->device();
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (slots_[i].image_available_sem != VK_NULL_HANDLE) {
            vkDestroySemaphore(dev, slots_[i].image_available_sem, nullptr);
            slots_[i].image_available_sem = VK_NULL_HANDLE;
        }
        if (slots_[i].cmd_pool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(dev, slots_[i].cmd_pool, nullptr);
            slots_[i].cmd_pool = VK_NULL_HANDLE;
            slots_[i].cmd = VK_NULL_HANDLE;
        }
        slots_[i].timeline_value = 0;
    }
    if (timeline_sem_ != VK_NULL_HANDLE) {
        vkDestroySemaphore(dev, timeline_sem_, nullptr);
        timeline_sem_ = VK_NULL_HANDLE;
    }
}

bool VulkanSwapchain::create_swapchain_internal(uint32_t width, uint32_t height) {
    if (!ctx_ || !ctx_->is_valid() || surface_ == VK_NULL_HANDLE) return false;
    if (width == 0 || height == 0) return false;

    VkPhysicalDevice phys = ctx_->physical_device();
    VkDevice dev = ctx_->device();

    VkBool32 supported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(phys, ctx_->graphics_queue_family(), surface_, &supported);
    if (!supported) {
        emit_log(log_cb_, "ERROR", "Graphics queue family %u does not support present on surface",
                 ctx_->graphics_queue_family());
        return false;
    }

    VkSurfaceCapabilitiesKHR surf_caps{};
    VkResult res = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, surface_, &surf_caps);
    if (res != VK_SUCCESS) {
        emit_log(log_cb_, "ERROR", "vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed: %d", static_cast<int>(res));
        return false;
    }

    // Preserve preTransform so the app handles rotation rather than Android's compositor.
    pre_transform_ = surf_caps.currentTransform;

    if (surf_caps.currentExtent.width != UINT32_MAX) {
        extent_ = surf_caps.currentExtent;
    } else {
        uint32_t req_w = width;
        uint32_t req_h = height;
        if (pre_transform_ == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ||
            pre_transform_ == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR) {
            std::swap(req_w, req_h);
        }
        extent_.width = std::clamp(req_w, surf_caps.minImageExtent.width, surf_caps.maxImageExtent.width);
        extent_.height = std::clamp(req_h, surf_caps.minImageExtent.height, surf_caps.maxImageExtent.height);
    }

    if (extent_.width == 0 || extent_.height == 0) return false;

    uint32_t fmt_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface_, &fmt_count, nullptr);
    if (fmt_count == 0) return false;
    std::vector<VkSurfaceFormatKHR> formats(fmt_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface_, &fmt_count, formats.data());

    VkSurfaceFormatKHR chosen = formats[0];
    for (const auto &f : formats) {
        if ((f.format == VK_FORMAT_R8G8B8A8_UNORM || f.format == VK_FORMAT_B8G8R8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = f;
            break;
        }
    }
    format_ = chosen.format;
    color_space_ = chosen.colorSpace;

    uint32_t min_images = std::max(surf_caps.minImageCount, frames_in_flight_);
    if (surf_caps.maxImageCount > 0 && min_images > surf_caps.maxImageCount) {
        min_images = surf_caps.maxImageCount;
    }

    VkCompositeAlphaFlagBitsKHR comp_alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(surf_caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)) {
        comp_alpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    }

    VkSwapchainKHR old_swapchain = swapchain_;

    VkSwapchainCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = surface_;
    sci.minImageCount = min_images;
    sci.imageFormat = format_;
    sci.imageColorSpace = color_space_;
    sci.imageExtent = extent_;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = pre_transform_;
    sci.compositeAlpha = comp_alpha;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;  // Deterministic frame pacing
    sci.clipped = VK_TRUE;
    sci.oldSwapchain = old_swapchain;

    VkSwapchainKHR new_swapchain = VK_NULL_HANDLE;
    res = vkCreateSwapchainKHR(dev, &sci, nullptr, &new_swapchain);
    if (res != VK_SUCCESS) {
        emit_log(log_cb_, "ERROR", "vkCreateSwapchainKHR failed: %d", static_cast<int>(res));
        if (res == VK_ERROR_DEVICE_LOST) device_lost_ = true;
        return false;
    }

    // Destroy old image views & swapchain now that new_swapchain took over.
    for (VkImageView iv : image_views_) {
        if (iv != VK_NULL_HANDLE) vkDestroyImageView(dev, iv, nullptr);
    }
    image_views_.clear();
    for (VkSemaphore s : render_finished_sems_) {
        if (s != VK_NULL_HANDLE) vkDestroySemaphore(dev, s, nullptr);
    }
    render_finished_sems_.clear();
    if (old_swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(dev, old_swapchain, nullptr);
    }
    swapchain_ = new_swapchain;

    uint32_t img_count = 0;
    vkGetSwapchainImagesKHR(dev, swapchain_, &img_count, nullptr);
    images_.resize(img_count);
    vkGetSwapchainImagesKHR(dev, swapchain_, &img_count, images_.data());

    image_views_.resize(img_count, VK_NULL_HANDLE);
    render_finished_sems_.resize(img_count, VK_NULL_HANDLE);

    VkSemaphoreCreateInfo bin_ci{};
    bin_ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    for (uint32_t i = 0; i < img_count; ++i) {
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = images_[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = format_;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount = 1;
        ivci.subresourceRange.layerCount = 1;
        if (vkCreateImageView(dev, &ivci, nullptr, &image_views_[i]) != VK_SUCCESS) {
            emit_log(log_cb_, "ERROR", "Failed to create swapchain image view %u", i);
            destroy_swapchain_only();
            return false;
        }
        if (vkCreateSemaphore(dev, &bin_ci, nullptr, &render_finished_sems_[i]) != VK_SUCCESS) {
            emit_log(log_cb_, "ERROR", "Failed to create render_finished semaphore %u", i);
            destroy_swapchain_only();
            return false;
        }
    }

    suboptimal_ = false;
    emit_log(log_cb_, "INFO", "Swapchain created: %ux%u, %u images, FIFO, preTransform=%u (%d deg)",
             extent_.width, extent_.height, img_count,
             static_cast<unsigned>(pre_transform_), rotation_degrees());
    return true;
}

void VulkanSwapchain::destroy_swapchain_only() {
    if (!ctx_ || !ctx_->is_valid()) return;
    VkDevice dev = ctx_->device();
    for (VkImageView iv : image_views_) {
        if (iv != VK_NULL_HANDLE) vkDestroyImageView(dev, iv, nullptr);
    }
    image_views_.clear();
    images_.clear();
    for (VkSemaphore s : render_finished_sems_) {
        if (s != VK_NULL_HANDLE) vkDestroySemaphore(dev, s, nullptr);
    }
    render_finished_sems_.clear();
    if (swapchain_ != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(dev, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
}

void VulkanSwapchain::wait_idle() {
    if (!ctx_ || !ctx_->is_valid() || timeline_sem_ == VK_NULL_HANDLE || timeline_counter_ == 0) {
        return;
    }
    VkSemaphoreWaitInfo wi{};
    wi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    wi.semaphoreCount = 1;
    wi.pSemaphores = &timeline_sem_;
    wi.pValues = &timeline_counter_;
    VkResult res = vkWaitSemaphores(ctx_->device(), &wi, UINT64_MAX);
    if (res == VK_ERROR_DEVICE_LOST) {
        device_lost_ = true;
    }
}

bool VulkanSwapchain::recreate(uint32_t width, uint32_t height) {
    if (!ctx_ || !ctx_->is_valid() || surface_ == VK_NULL_HANDLE) return false;
    wait_idle();
    return create_swapchain_internal(width, height);
}

void VulkanSwapchain::on_surface_lost() {
    wait_idle();
    destroy_swapchain_only();
    surface_ = VK_NULL_HANDLE;
    emit_log(log_cb_, "INFO", "Swapchain released on surface loss");
}

bool VulkanSwapchain::on_surface_created(VkSurfaceKHR surface, uint32_t width, uint32_t height) {
    wait_idle();
    destroy_swapchain_only();
    surface_ = surface;
    return create_swapchain_internal(width, height);
}

FrameStatus VulkanSwapchain::begin_frame(FrameInfo &out) {
    if (device_lost_) return FrameStatus::DeviceLost;
    if (!ctx_ || !ctx_->is_valid() || swapchain_ == VK_NULL_HANDLE) return FrameStatus::SurfaceLost;

    FrameSlot &slot = slots_[current_slot_];
    if (slot.timeline_value > 0) {
        VkSemaphoreWaitInfo wi{};
        wi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        wi.semaphoreCount = 1;
        wi.pSemaphores = &timeline_sem_;
        wi.pValues = &slot.timeline_value;
        VkResult wres = vkWaitSemaphores(ctx_->device(), &wi, UINT64_MAX);
        if (wres == VK_ERROR_DEVICE_LOST) {
            device_lost_ = true;
            return FrameStatus::DeviceLost;
        }
        if (wres != VK_SUCCESS) return FrameStatus::Error;
    }

    uint32_t img_idx = 0;
    VkResult ares = vkAcquireNextImageKHR(ctx_->device(), swapchain_, UINT64_MAX,
                                          slot.image_available_sem, VK_NULL_HANDLE, &img_idx);
    if (ares == VK_ERROR_OUT_OF_DATE_KHR) {
        return FrameStatus::OutOfDate;
    }
    if (ares == VK_ERROR_SURFACE_LOST_KHR) {
        return FrameStatus::SurfaceLost;
    }
    if (ares == VK_ERROR_DEVICE_LOST) {
        device_lost_ = true;
        return FrameStatus::DeviceLost;
    }
    if (ares == VK_SUBOPTIMAL_KHR) {
        suboptimal_ = true;
    } else if (ares != VK_SUCCESS) {
        return FrameStatus::Error;
    }

    vkResetCommandPool(ctx_->device(), slot.cmd_pool, 0);

    VkCommandBufferBeginInfo cbbi{};
    cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(slot.cmd, &cbbi) != VK_SUCCESS) {
        return FrameStatus::Error;
    }

    out.frame_slot = current_slot_;
    out.image_index = img_idx;
    out.image = images_[img_idx];
    out.image_view = image_views_[img_idx];
    out.cmd = slot.cmd;
    out.extent = extent_;
    out.pre_transform = pre_transform_;
    out.rotation_degrees = rotation_degrees();
    out.timeline_value = timeline_counter_ + 1;
    return FrameStatus::Ok;
}

FrameStatus VulkanSwapchain::submit_and_present(const FrameInfo &frame) {
    if (device_lost_) return FrameStatus::DeviceLost;
    if (!ctx_ || !ctx_->is_valid() || swapchain_ == VK_NULL_HANDLE) return FrameStatus::SurfaceLost;

    FrameSlot &slot = slots_[frame.frame_slot];
    if (vkEndCommandBuffer(frame.cmd) != VK_SUCCESS) {
        return FrameStatus::Error;
    }

    const uint64_t signal_val = ++timeline_counter_;
    slot.timeline_value = signal_val;

    VkSemaphoreSubmitInfo wait_sem{};
    wait_sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    wait_sem.semaphore = slot.image_available_sem;
    wait_sem.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkCommandBufferSubmitInfo cmd_info{};
    cmd_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cmd_info.commandBuffer = frame.cmd;

    VkSemaphoreSubmitInfo signal_sems[2]{};
    signal_sems[0].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    signal_sems[0].semaphore = render_finished_sems_[frame.image_index];
    signal_sems[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    signal_sems[1].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    signal_sems[1].semaphore = timeline_sem_;
    signal_sems[1].value = signal_val;
    signal_sems[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    VkSubmitInfo2 submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.waitSemaphoreInfoCount = 1;
    submit.pWaitSemaphoreInfos = &wait_sem;
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &cmd_info;
    submit.signalSemaphoreInfoCount = 2;
    submit.pSignalSemaphoreInfos = signal_sems;

    VkResult sres = vkQueueSubmit2(ctx_->graphics_queue(), 1, &submit, VK_NULL_HANDLE);
    if (sres == VK_ERROR_DEVICE_LOST) {
        device_lost_ = true;
        return FrameStatus::DeviceLost;
    }
    if (sres != VK_SUCCESS) {
        return FrameStatus::Error;
    }

    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &render_finished_sems_[frame.image_index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &frame.image_index;

    VkResult pres = vkQueuePresentKHR(ctx_->graphics_queue(), &pi);
    current_slot_ = (current_slot_ + 1) % frames_in_flight_;

    if (pres == VK_ERROR_OUT_OF_DATE_KHR) {
        return FrameStatus::OutOfDate;
    }
    if (pres == VK_ERROR_SURFACE_LOST_KHR) {
        return FrameStatus::SurfaceLost;
    }
    if (pres == VK_ERROR_DEVICE_LOST) {
        device_lost_ = true;
        return FrameStatus::DeviceLost;
    }
    if (pres == VK_SUBOPTIMAL_KHR || suboptimal_) {
        suboptimal_ = false;
        return FrameStatus::Suboptimal;
    }
    if (pres != VK_SUCCESS) {
        return FrameStatus::Error;
    }
    return FrameStatus::Ok;
}

}  // namespace vk_native
