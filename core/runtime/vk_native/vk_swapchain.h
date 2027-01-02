// Vulkan 1.3 swapchain with preTransform rotation reporting, VK_PRESENT_MODE_FIFO_KHR
// frame pacing, 2-3 frames in flight, timeline semaphore synchronization (zero
// vkDeviceWaitIdle in the frame loop), and Android pause/resume surface lifecycle.
#pragma once

#include <volk.h>

#include <array>
#include <cstdint>
#include <vector>

#include "vk_context.h"

namespace vk_native {

constexpr uint32_t kMinFramesInFlight = 2;
constexpr uint32_t kMaxFramesInFlight = 3;

enum class FrameStatus {
    Ok,
    Suboptimal,
    OutOfDate,
    SurfaceLost,
    DeviceLost,
    Error,
};

struct FrameInfo {
    uint32_t frame_slot = 0;
    uint32_t image_index = 0;
    VkImage image = VK_NULL_HANDLE;
    VkImageView image_view = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkExtent2D extent{};
    VkSurfaceTransformFlagBitsKHR pre_transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    int rotation_degrees = 0;
    uint64_t timeline_value = 0;
};

// Pure helper: converts VkSurfaceTransformFlagBitsKHR to clockwise rotation degrees (0, 90, 180, 270).
int surface_transform_to_degrees(VkSurfaceTransformFlagBitsKHR transform) noexcept;

class VulkanSwapchain {
public:
    VulkanSwapchain() = default;
    ~VulkanSwapchain();

    VulkanSwapchain(const VulkanSwapchain &) = delete;
    VulkanSwapchain &operator=(const VulkanSwapchain &) = delete;

    // Initializes swapchain infrastructure (timeline semaphore + per-frame command pools)
    // and creates the initial VkSwapchainKHR if `surface != VK_NULL_HANDLE`.
    bool init(const VulkanContext *ctx,
              VkSurfaceKHR surface,
              uint32_t width,
              uint32_t height,
              uint32_t frames_in_flight = 3,
              LogCallback log_cb = nullptr);

    void shutdown();

    // Recreates the swapchain for new window dimensions or after OutOfDate/Suboptimal.
    bool recreate(uint32_t width, uint32_t height);

    // Android lifecycle: call on APP_CMD_TERM_WINDOW / pause before destroying VkSurfaceKHR.
    void on_surface_lost();

    // Android lifecycle: call on APP_CMD_INIT_WINDOW / resume with the new VkSurfaceKHR.
    bool on_surface_created(VkSurfaceKHR surface, uint32_t width, uint32_t height);

    // Acquires next swapchain image and begins the frame's command buffer.
    // Waits only on the reused frame slot's timeline semaphore value (never vkDeviceWaitIdle).
    FrameStatus begin_frame(FrameInfo &out);

    // Ends the command buffer, submits via vkQueueSubmit2 (signaling both binary present
    // semaphore and timeline semaphore), and presents with VK_PRESENT_MODE_FIFO_KHR.
    FrameStatus submit_and_present(const FrameInfo &frame);

    // Waits for all in-flight GPU work via timeline semaphore (never vkDeviceWaitIdle).
    void wait_idle();

    bool is_ready() const noexcept { return swapchain_ != VK_NULL_HANDLE && !device_lost_; }
    bool is_device_lost() const noexcept { return device_lost_; }
    VkFormat format() const noexcept { return format_; }
    VkExtent2D extent() const noexcept { return extent_; }
    VkSurfaceTransformFlagBitsKHR pre_transform() const noexcept { return pre_transform_; }
    int rotation_degrees() const noexcept { return surface_transform_to_degrees(pre_transform_); }
    uint32_t frames_in_flight() const noexcept { return frames_in_flight_; }
    uint64_t current_timeline_value() const noexcept { return timeline_counter_; }

private:
    struct FrameSlot {
        VkCommandPool cmd_pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkSemaphore image_available_sem = VK_NULL_HANDLE;
        uint64_t timeline_value = 0;
    };

    bool create_sync_objects();
    void destroy_sync_objects();
    bool create_swapchain_internal(uint32_t width, uint32_t height);
    void destroy_swapchain_only();

    const VulkanContext *ctx_ = nullptr;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkColorSpaceKHR color_space_ = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkExtent2D extent_{};
    VkSurfaceTransformFlagBitsKHR pre_transform_ = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;

    std::vector<VkImage> images_;
    std::vector<VkImageView> image_views_;
    std::vector<VkSemaphore> render_finished_sems_;

    std::array<FrameSlot, kMaxFramesInFlight> slots_{};
    uint32_t frames_in_flight_ = 3;
    uint32_t current_slot_ = 0;

    VkSemaphore timeline_sem_ = VK_NULL_HANDLE;
    uint64_t timeline_counter_ = 0;

    bool suboptimal_ = false;
    bool device_lost_ = false;
    LogCallback log_cb_ = nullptr;
};

}  // namespace vk_native
