// pntvk: Android-side Vulkan daemon for Windows Vulkan programs (driver/vulkan).
// Mirrors pntgpu (driver/gpu/server.cpp):
//   descriptor 3: SOCK_SEQPACKET control socket to the kernel (queries + memory FD passing)
//   descriptor 4: shared memfd containing pntvk::Header + pntvk::kRingSize command ring
//
// Supports `pntvk --probe` to check Vulkan availability and print basic device info.
#include <fcntl.h>
#include <linux/futex.h>
#include <linux/memfd.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <type_traits>

#include "../common/vk_protocol.hpp"
#include "daemon_loop.hpp"
#include "vk_features_abi.hpp"
#include "vk_limits_abi.hpp"
#include "handle_table.hpp"
#include "ring.hpp"
#include "server_dispatch.hpp"
#include "triangle.hpp"
#include "modern_wire.hpp"

using namespace pntvk;

namespace {

void wake_all(volatile u32* word) {
    syscall(SYS_futex, word, FUTEX_WAKE, INT32_MAX, nullptr, nullptr, 0);
}

struct PhysicalDeviceState {
    VkPhysicalDevice device = VK_NULL_HANDLE;
    u32 host_api_version = VK_API_VERSION_1_0;
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceLimits exposed_limits{};
    VkPhysicalDeviceFeatures features{};
    u64 allowed_features_lo = 0;
    PhysicalDeviceFeaturesExtPayload ext_features{};
    bool host_has_sdp_ext = false;
    bool allowed_shader_draw_params = false;
    VkPhysicalDeviceMemoryProperties memory{};
    std::vector<VkQueueFamilyProperties> queues;
    u32 timestamp_bits(u32 family) const {
        const auto& q = queues[family];
        if (!(q.queueFlags & VK_QUEUE_GRAPHICS_BIT) || !(props.limits.timestampPeriod > 0) ||
            q.timestampValidBits < 36 || q.timestampValidBits > 64) return 0;
        return q.timestampValidBits;
    }
    std::vector<VkExtensionProperties> host_device_exts;
    std::vector<SurfaceFormatPayload> surface_formats;
};

struct LogicalDeviceState {
    bool compute = false;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    VkPhysicalDeviceLimits limits{};
    VkPhysicalDeviceDepthStencilResolveProperties resolve{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES};
    VkDevice device = VK_NULL_HANDLE;
    u64 enabled = 0;
    u32 timestamp_bits = 0;
    bool precise = false, statistics = false;
    struct {
        PFN_vkGetSemaphoreCounterValue counter{};
        PFN_vkWaitSemaphores wait{};
        PFN_vkSignalSemaphore signal{};
        PFN_vkResetQueryPool reset{};
        PFN_vkQueueSubmit2 submit{};
        PFN_vkCmdPipelineBarrier2 barrier{};
        PFN_vkCmdWriteTimestamp2 timestamp{};
        PFN_vkCmdSetEvent2 set_event{};
        PFN_vkCmdResetEvent2 reset_event{};
        PFN_vkCmdWaitEvents2 wait_events{};
        PFN_vkCmdBeginRendering begin_rendering{};
        PFN_vkCmdEndRendering end_rendering{};
    } fn;
    VkQueue queue = VK_NULL_HANDLE;
    u32 queue_family = 0;
    u32 max_image_dim_2d = 4096;
    bool multi_draw_indirect = false;
    bool shader_draw_parameters = false;
    u32 max_draw_indirect_count = 1;
    VkPhysicalDeviceMemoryProperties memory{};
    std::vector<SurfaceFormatPayload> surface_formats;
};

struct SurfaceState {
    u64 owner_instance = 0;
    u64 hwnd = 0;
};

VkImageLayout sanitize_layout(VkImageLayout layout) {
    return layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : layout;
}

bool is_supported_swapchain_format(u32 fmt) {
    return fmt == VK_FORMAT_B8G8R8A8_UNORM || fmt == VK_FORMAT_R8G8B8A8_UNORM ||
           fmt == VK_FORMAT_B8G8R8A8_SRGB || fmt == VK_FORMAT_R8G8B8A8_SRGB;
}

struct SwapchainState {
    u64 owner_device = 0;
    u64 surface = 0;
    u64 hwnd = 0;
    VkDevice device = VK_NULL_HANDLE;
    u32 width = 0;
    u32 height = 0;
    u32 format = 0;
    u32 stride = 0;
    u32 next_index = 0;
    u64 frame_bytes = 0;
    u64 map_bytes = 0;
    int present_fd = -1;
    void* present_map = nullptr;
    VkCommandPool present_pool = VK_NULL_HANDLE;
    VkCommandBuffer present_cmd = VK_NULL_HANDLE;
    VkFence present_fence = VK_NULL_HANDLE;
    VkBuffer staging_buf = VK_NULL_HANDLE;
    VkDeviceMemory staging_mem = VK_NULL_HANDLE;
    void* staging_ptr = nullptr;
    bool staging_coherent = false;
    bool present_inflight = false;
    std::vector<u64> image_handles;
    std::vector<u64> memory_handles;
    std::vector<VkImageLayout> image_layouts;
};

void destroy_swapchain_present(SwapchainState& sw) {
    if (sw.device != VK_NULL_HANDLE) {
        if (sw.present_fence != VK_NULL_HANDLE) {
            vkDestroyFence(sw.device, sw.present_fence, nullptr);
            sw.present_fence = VK_NULL_HANDLE;
        }
        sw.present_inflight = false;
        if (sw.present_pool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(sw.device, sw.present_pool, nullptr);
            sw.present_pool = VK_NULL_HANDLE;
            sw.present_cmd = VK_NULL_HANDLE;
        }
        if (sw.staging_ptr && sw.staging_mem != VK_NULL_HANDLE) {
            vkUnmapMemory(sw.device, sw.staging_mem);
            sw.staging_ptr = nullptr;
        }
        if (sw.staging_buf != VK_NULL_HANDLE) {
            vkDestroyBuffer(sw.device, sw.staging_buf, nullptr);
            sw.staging_buf = VK_NULL_HANDLE;
        }
        if (sw.staging_mem != VK_NULL_HANDLE) {
            vkFreeMemory(sw.device, sw.staging_mem, nullptr);
            sw.staging_mem = VK_NULL_HANDLE;
        }
    }
    if (sw.present_map && sw.present_map != MAP_FAILED) {
        munmap(sw.present_map, static_cast<size_t>(sw.map_bytes));
        sw.present_map = nullptr;
    }
    if (sw.present_fd >= 0) {
        ::close(sw.present_fd);
        sw.present_fd = -1;
    }
    sw.map_bytes = 0;
}

bool init_swapchain_present(const LogicalDeviceState& dev, SwapchainState& sw) {
    sw.frame_bytes = static_cast<u64>(sw.width) * sw.height * 4ull;
    sw.stride = sw.width * 4u;
    sw.map_bytes = (sw.frame_bytes + 4095ull) & ~4095ull;

    sw.present_fd = static_cast<int>(syscall(SYS_memfd_create, "pntvk-present", MFD_CLOEXEC));
    if (sw.present_fd < 0 || ftruncate(sw.present_fd, static_cast<off_t>(sw.map_bytes)) != 0) {
        destroy_swapchain_present(sw);
        return false;
    }
    sw.present_map = mmap(nullptr, static_cast<size_t>(sw.map_bytes), PROT_READ | PROT_WRITE, MAP_SHARED, sw.present_fd, 0);
    if (sw.present_map == MAP_FAILED) {
        sw.present_map = nullptr;
        destroy_swapchain_present(sw);
        return false;
    }

    VkCommandPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = dev.queue_family;
    if (vkCreateCommandPool(dev.device, &pci, nullptr, &sw.present_pool) != VK_SUCCESS) {
        destroy_swapchain_present(sw);
        return false;
    }
    VkCommandBufferAllocateInfo cai{};
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = sw.present_pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(dev.device, &cai, &sw.present_cmd) != VK_SUCCESS) {
        destroy_swapchain_present(sw);
        return false;
    }
    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(dev.device, &fci, nullptr, &sw.present_fence) != VK_SUCCESS) {
        destroy_swapchain_present(sw);
        return false;
    }

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = sw.frame_bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(dev.device, &bci, nullptr, &sw.staging_buf) != VK_SUCCESS) {
        destroy_swapchain_present(sw);
        return false;
    }
    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(dev.device, sw.staging_buf, &mr);
    auto pick_type = [&](VkMemoryPropertyFlags want) -> u32 {
        for (u32 t = 0; t < dev.memory.memoryTypeCount; ++t) {
            if ((mr.memoryTypeBits & (1u << t)) && (dev.memory.memoryTypes[t].propertyFlags & want) == want) return t;
        }
        return ~0u;
    };
    u32 mem_type = pick_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                             VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (mem_type == ~0u) mem_type = pick_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mem_type == ~0u) mem_type = pick_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    if (mem_type == ~0u) {
        destroy_swapchain_present(sw);
        return false;
    }
    sw.staging_coherent = (dev.memory.memoryTypes[mem_type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = mem_type;
    if (vkAllocateMemory(dev.device, &mai, nullptr, &sw.staging_mem) != VK_SUCCESS) {
        destroy_swapchain_present(sw);
        return false;
    }
    if (vkBindBufferMemory(dev.device, sw.staging_buf, sw.staging_mem, 0) != VK_SUCCESS) {
        destroy_swapchain_present(sw);
        return false;
    }
    if (vkMapMemory(dev.device, sw.staging_mem, 0, VK_WHOLE_SIZE, 0, &sw.staging_ptr) != VK_SUCCESS || !sw.staging_ptr) {
        sw.staging_ptr = nullptr;
        destroy_swapchain_present(sw);
        return false;
    }
    return true;
}

struct ShaderModuleState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkShaderModule module = VK_NULL_HANDLE;
};

struct BufferState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    u64 size = 0;
    u32 usage = 0;
};

struct MemoryState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    u64 size = 0;
};

struct ImageState {
    u32 width{}, height{}, samples{}, usage{};
    u32 levels = 1, layers = 1;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    u64 swapchain_id = 0;
    u32 swapchain_index = 0;
};

struct ImageViewState {
    VkImageViewCreateInfo info{};
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    u64 image = 0;
};

struct FenceState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
};

struct SemaphoreState {
    bool timeline = false;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkSemaphore semaphore = VK_NULL_HANDLE;
};

struct CommandPoolState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    u64 reset_gen = 1;
};

struct RenderPassState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkRenderPass rp = VK_NULL_HANDLE;
    VkImageLayout final_layout = VK_IMAGE_LAYOUT_UNDEFINED;
};

struct FramebufferState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
    u64 color_image = 0;
};

struct PipelineLayoutState {
    std::vector<VkPushConstantRange> ranges;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
};

struct PipelineState {
    bool compute = false;
    RenderingFormats formats{};
    bool dynamic = false;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
};

struct PendingLayoutOp {
    u64 image = 0;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
};

struct CommandBufferState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    u64 pool_handle = 0;
    u64 pool_gen = 0;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    std::pair<u64, u32> active_queries[3]{};
    u64 active_fb = 0;
    u64 active_rp = 0;
    bool dynamic = false;
    RenderingFormats rendering{};
    bool compute_bound = false;
    bool recording = false, bound = false, bound_dynamic = false;
    RenderingFormats pipeline_formats{};
    bool compatible() const {
        if (!recording || !bound) return false;
        if (!dynamic) return active_rp && !bound_dynamic;
        auto f = rendering;
        if (!f.samples) f.samples = pipeline_formats.samples;
        return bound_dynamic && pipeline_formats == f;
    }
    bool inside() const { return active_rp || dynamic; }
    std::vector<PendingLayoutOp> pending_layouts;
};

struct SamplerState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
};

struct DescriptorSetLayoutState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
};

struct DescriptorPoolState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
};

struct DescriptorSetState {
    u64 owner_device = 0;
    u64 owner_pool = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
};

struct VulkanDaemon final : ControlHandler, Backend {
    Header* header = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    u32 api_version = VK_API_VERSION_1_0;
    std::vector<VkExtensionProperties> instance_exts;
    std::vector<u64> physical_handles;
    HandleTable<PhysicalDeviceState> physicals;
    HandleTable<LogicalDeviceState> devices;
    HandleTable<ShaderModuleState> shaders;
    HandleTable<BufferState> buffers;
    HandleTable<MemoryState> memories;
    HandleTable<ImageState> images;
    HandleTable<ImageViewState> image_views;
    HandleTable<FenceState> fences;
    HandleTable<SemaphoreState> semaphores;
    HandleTable<CommandPoolState> command_pools;
    HandleTable<RenderPassState> render_passes;
    HandleTable<FramebufferState> framebuffers;
    HandleTable<PipelineLayoutState> pipeline_layouts;
    HandleTable<PipelineState> pipelines;
    HandleTable<CommandBufferState> command_buffers;
    HandleTable<SurfaceState> surfaces;
    HandleTable<SwapchainState> swapchains;
    HandleTable<SamplerState> samplers;
    HandleTable<DescriptorSetLayoutState> descriptor_set_layouts;
    HandleTable<DescriptorPoolState> descriptor_pools;
    HandleTable<DescriptorSetState> descriptor_sets;
    u32 next_mem_id = 1;

    bool init(bool probe) {
        u32 host_api_version = VK_API_VERSION_1_0;
        if (auto enum_ver = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
                vkGetInstanceProcAddr(nullptr, "vkEnumerateInstanceVersion"))) {
            if (enum_ver(&host_api_version) != VK_SUCCESS) host_api_version = VK_API_VERSION_1_0;
        }
        // Only advertise the Vulkan API version supported end-to-end by pntvk itself.
        api_version = std::min(host_api_version, kMaxExposedApiVersion);

        // Expose only instance extensions implemented end-to-end by pntvk (no host VK_KHR_android_surface leak).
        instance_exts.clear();
        auto add_inst_ext = [&](const char* name, u32 spec) {
            VkExtensionProperties ep{};
            std::strncpy(ep.extensionName, name, sizeof(ep.extensionName) - 1);
            ep.specVersion = spec;
            instance_exts.push_back(ep);
        };
        add_inst_ext("VK_KHR_surface", 25);
        add_inst_ext("VK_KHR_win32_surface", 6);
        add_inst_ext("VK_KHR_get_surface_capabilities2", 1);
        add_inst_ext("VK_KHR_get_physical_device_properties2", 2);

        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.pApplicationName = "PocketNT pntvk";
        app.apiVersion = host_api_version;

        VkInstanceCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ci.pApplicationInfo = &app;
        if (vkCreateInstance(&ci, nullptr, &instance) != VK_SUCCESS) {
            if (probe) std::puts("no: vkCreateInstance failed");
            return false;
        }

        u32 dev_count = 0;
        if (vkEnumeratePhysicalDevices(instance, &dev_count, nullptr) != VK_SUCCESS || dev_count == 0) {
            if (probe) std::puts("no: no Vulkan physical device");
            return false;
        }
        std::vector<VkPhysicalDevice> devs(dev_count);
        if (vkEnumeratePhysicalDevices(instance, &dev_count, devs.data()) != VK_SUCCESS || dev_count == 0) {
            if (probe) std::puts("no: vkEnumeratePhysicalDevices failed");
            return false;
        }
        devs.resize(dev_count);

        for (VkPhysicalDevice pd : devs) {
            auto st = std::make_shared<PhysicalDeviceState>();
            st->device = pd;
            vkGetPhysicalDeviceProperties(pd, &st->props);
            st->host_api_version = std::min(host_api_version, st->props.apiVersion);
            vkGetPhysicalDeviceFeatures(pd, &st->features);
            const auto* fields = reinterpret_cast<const VkBool32*>(&st->features);
            u64 host_feat_lo = 0;
            for (u32 i = 0; i < 55; ++i) {
                if (fields[i]) host_feat_lo |= (1ull << i);
            }
            st->allowed_features_lo = host_feat_lo & kSupportedFeaturesLo;
            vkGetPhysicalDeviceMemoryProperties(pd, &st->memory);
            u32 qn = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, nullptr);
            if (qn) {
                st->queues.resize(qn);
                vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, st->queues.data());
                st->queues.resize(qn);
            }
            u32 en = 0;
            if (vkEnumerateDeviceExtensionProperties(pd, nullptr, &en, nullptr) == VK_SUCCESS && en) {
                st->host_device_exts.resize(en);
                if (vkEnumerateDeviceExtensionProperties(pd, nullptr, &en, st->host_device_exts.data()) != VK_SUCCESS) {
                    st->host_device_exts.clear();
                } else {
                    st->host_device_exts.resize(en);
                }
            }
            auto host_has_ext = [&](const char* ext_name) {
                for (const auto& ep : st->host_device_exts) {
                    if (std::strcmp(ep.extensionName, ext_name) == 0) return true;
                }
                return false;
            };
            st->host_has_sdp_ext = host_has_ext(VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME);
            const bool host_has_rob2_ext = host_has_ext("VK_EXT_robustness2");

            // Query real host GPU features via official Vulkan 1.1 / KHR_get_physical_device_properties2.
            auto pack_bools = [](const void* struct_ptr, u32 count) -> u64 {
                const auto* p = reinterpret_cast<const VkBool32*>(
                    reinterpret_cast<const u8*>(struct_ptr) + sizeof(VkBaseOutStructure));
                u64 bits = 0;
                for (u32 i = 0; i < count; ++i) {
                    if (p[i]) bits |= (1ull << i);
                }
                return bits;
            };
            st->ext_features.host_core_lo = host_feat_lo;
            st->ext_features.bridge_core_lo = st->allowed_features_lo;
            bool host_sdp_feat = st->host_has_sdp_ext;
            auto get_feats2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
                vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2"));
            if (!get_feats2) {
                get_feats2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
                    vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2KHR"));
            }
            if (get_feats2 && st->host_api_version >= VK_API_VERSION_1_1) {
                VkPhysicalDeviceFeatures2 f2{};
                f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
                VkPhysicalDeviceVulkan11Features vk11{};
                VkPhysicalDeviceVulkan12Features vk12{};
                VkPhysicalDeviceVulkan13Features vk13{};
                VkPhysicalDeviceShaderDrawParametersFeatures sdp{};
                VkPhysicalDeviceRobustness2FeaturesEXT rob2{};
                void* tail = nullptr;
                auto chain = [&](void* node) {
                    reinterpret_cast<VkBaseOutStructure*>(node)->pNext = reinterpret_cast<VkBaseOutStructure*>(tail);
                    tail = node;
                };
                if (st->host_api_version >= VK_API_VERSION_1_2) {
                    vk11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
                    chain(&vk11);
                } else {
                    sdp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES;
                    chain(&sdp);
                }
                if (st->host_api_version >= VK_API_VERSION_1_2) {
                    vk12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
                    chain(&vk12);
                }
                if (st->host_api_version >= VK_API_VERSION_1_3) {
                    vk13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
                    chain(&vk13);
                }
                if (host_has_rob2_ext) {
                    rob2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
                    chain(&rob2);
                }
                VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
                VkPhysicalDeviceHostQueryResetFeatures reset{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES};
                VkPhysicalDeviceVulkanMemoryModelFeatures model{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES};
                VkPhysicalDeviceSynchronization2Features sync{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
                if (st->host_api_version < VK_API_VERSION_1_2) {
                    if (host_has_ext("VK_KHR_timeline_semaphore")) chain(&timeline);
                    if (host_has_ext("VK_EXT_host_query_reset")) chain(&reset);
                    if (host_has_ext("VK_KHR_vulkan_memory_model")) chain(&model);
                }
                if (st->host_api_version < VK_API_VERSION_1_3 && host_has_ext("VK_KHR_synchronization2")) chain(&sync);
                VkPhysicalDeviceDynamicRenderingFeatures rendering{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
                if (st->host_api_version >= VK_API_VERSION_1_2 && st->host_api_version < VK_API_VERSION_1_3 &&
                    host_has_ext("VK_KHR_dynamic_rendering")) chain(&rendering);
                f2.pNext = tail;
                get_feats2(pd, &f2);
                if (st->host_api_version >= VK_API_VERSION_1_2) {
                    st->ext_features.host_vk11 = pack_bools(&vk11, 12u);
                    if (vk11.shaderDrawParameters) host_sdp_feat = true;
                } else if (sdp.shaderDrawParameters) {
                    st->ext_features.host_vk11 |= (1ull << 11);
                    host_sdp_feat = true;
                }
                if (st->host_api_version >= VK_API_VERSION_1_2) {
                    st->ext_features.host_vk12 = pack_bools(&vk12, 47u);
                }
                if (st->host_api_version >= VK_API_VERSION_1_3) {
                    st->ext_features.host_vk13 = pack_bools(&vk13, 15u);
                }
                auto& ef = st->ext_features;
                if (timeline.timelineSemaphore) ef.host_vk12 |= kTimeline;
                if (reset.hostQueryReset) ef.host_vk12 |= kHostReset;
                if (model.vulkanMemoryModel) ef.host_vk12 |= kMemoryModel;
                if (model.vulkanMemoryModelDeviceScope) ef.host_vk12 |= kMemoryScope;
                if (model.vulkanMemoryModelAvailabilityVisibilityChains) ef.host_vk12 |= kMemoryChains;
                if (rendering.dynamicRendering) ef.host_vk13 |= kRendering;
                if (sync.synchronization2) ef.host_vk13 |= kSync2;
                ef.bridge_vk12 = ef.host_vk12 & kSupportedVk12Features;
                ef.bridge_vk13 = ef.host_vk13 & kSupportedVk13Features;
                if (!(ef.bridge_vk12 & kMemoryModel)) ef.bridge_vk12 &= ~(kMemoryScope | kMemoryChains);
                if (ef.bridge_vk12 & kTimeline) {
                    VkPhysicalDeviceTimelineSemaphoreProperties tp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES};
                    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &tp};
                    vkGetPhysicalDeviceProperties2(pd, &props);
                    ef.max_timeline_difference = tp.maxTimelineSemaphoreValueDifference;
                    if (!ef.max_timeline_difference) ef.bridge_vk12 &= ~kTimeline;
                }
                ef.bridge_ext_flags = ef.bridge_vk12 | ef.bridge_vk13;
                if (host_has_rob2_ext) {
                    st->ext_features.host_rob2 = pack_bools(&rob2, 3u);
                }
            }
            // Only expose shaderDrawParameters end-to-end when host supports it via VK 1.1 or KHR extension.
            st->allowed_shader_draw_params = host_sdp_feat;
            if (st->allowed_shader_draw_params) {
                st->ext_features.bridge_vk11 = kSupportedVk11Features;
                st->ext_features.bridge_ext_flags |= kExtFeatShaderDrawParameters;
            }

            // Audit exposed limits so they honestly match what the bridge implements end-to-end.
            st->exposed_limits = st->props.limits;
            // Preserve the host period; timestamp support is per exposed graphics queue.
            for (u32 i = 0; i < st->queues.size(); ++i) {
                if ((st->queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && !st->timestamp_bits(i))
                    st->exposed_limits.timestampComputeAndGraphics = VK_FALSE;
            }
            st->exposed_limits.sparseAddressSpaceSize = 0;
            st->exposed_limits.maxPushConstantsSize = std::min(kPushBytes, st->props.limits.maxPushConstantsSize);
            st->exposed_limits.maxBoundDescriptorSets =
                std::min<u32>(st->exposed_limits.maxBoundDescriptorSets, kMaxPipelineDescriptorSetLayouts);
            st->exposed_limits.maxVertexInputAttributes = std::min(kVertexSlots, st->props.limits.maxVertexInputAttributes);
            st->exposed_limits.maxVertexInputBindings = std::min(kVertexSlots, st->props.limits.maxVertexInputBindings);
            st->exposed_limits.maxViewports = 1;
            st->exposed_limits.maxColorAttachments = (st->ext_features.bridge_vk13 & kRendering) ?
                std::min({kColors, st->props.limits.maxColorAttachments, st->props.limits.maxFragmentOutputAttachments}) : 1;
            st->exposed_limits.maxFragmentOutputAttachments = (st->ext_features.bridge_vk13 & kRendering) ?
                std::min({kColors, st->props.limits.maxColorAttachments, st->props.limits.maxFragmentOutputAttachments}) : 1;
            if ((st->allowed_features_lo & (1ull << 9)) != 0) {
                st->exposed_limits.maxDrawIndirectCount =
                    std::min<u32>(std::max<u32>(1u, st->props.limits.maxDrawIndirectCount), kMaxDrawIndirectCount);
            } else {
                st->exposed_limits.maxDrawIndirectCount = 1u;
            }
            if ((st->allowed_features_lo & (1ull << 19)) == 0) {
                st->exposed_limits.maxSamplerAnisotropy = 1.0f;
            }
            st->exposed_limits.maxGeometryShaderInvocations = 0;
            st->exposed_limits.maxGeometryInputComponents = 0;
            st->exposed_limits.maxGeometryOutputComponents = 0;
            st->exposed_limits.maxGeometryOutputVertices = 0;
            st->exposed_limits.maxGeometryTotalOutputComponents = 0;
            st->exposed_limits.maxTessellationGenerationLevel = 0;
            st->exposed_limits.maxTessellationPatchSize = 0;
            st->exposed_limits.maxTessellationControlPerVertexInputComponents = 0;
            st->exposed_limits.maxTessellationControlPerVertexOutputComponents = 0;
            st->exposed_limits.maxTessellationControlPerPatchOutputComponents = 0;
            st->exposed_limits.maxTessellationControlTotalOutputComponents = 0;
            st->exposed_limits.maxTessellationEvaluationInputComponents = 0;
            st->exposed_limits.maxTessellationEvaluationOutputComponents = 0;

            // Only advertise swapchain formats genuinely supported by the host GPU for offscreen present.
            const VkFormat kCandidates[] = {
                VK_FORMAT_B8G8R8A8_UNORM,
                VK_FORMAT_R8G8B8A8_UNORM,
                VK_FORMAT_B8G8R8A8_SRGB,
                VK_FORMAT_R8G8B8A8_SRGB,
            };
            const VkImageUsageFlags sw_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                               VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            for (VkFormat fmt : kCandidates) {
                VkImageFormatProperties ifp{};
                if (vkGetPhysicalDeviceImageFormatProperties(pd, fmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                                             sw_usage, 0, &ifp) == VK_SUCCESS &&
                    ifp.maxExtent.width >= 1 && ifp.maxExtent.height >= 1) {
                    st->surface_formats.push_back({static_cast<u32>(fmt), 0u});  // VK_COLOR_SPACE_SRGB_NONLINEAR_KHR
                }
            }
            const u64 h = physicals.insert(std::move(st));
            if (h) physical_handles.push_back(h);
        }

        if (probe) {
            auto first = physicals.get(physical_handles[0]);
            const u32 hv = first ? first->host_api_version : host_api_version;
            const u32 ev = std::min(hv, kMaxExposedApiVersion);
            std::printf("gpu %s\nvulkan %u.%u.%u\nhost_vulkan %u.%u.%u\ndevices %zu\n",
                        first ? first->props.deviceName : "unknown",
                        VK_API_VERSION_MAJOR(ev), VK_API_VERSION_MINOR(ev), VK_API_VERSION_PATCH(ev),
                        VK_API_VERSION_MAJOR(hv), VK_API_VERSION_MINOR(hv), VK_API_VERSION_PATCH(hv),
                        physical_handles.size());
            if (first) {
                const auto& ef = first->ext_features;
                std::printf("host_multi_draw_indirect %u\nbridge_multi_draw_indirect %u\n"
                            "host_shader_draw_params %u\nbridge_shader_draw_params %u\n"
                            "host_query_reset %u\nhost_timeline_sem %u\nhost_vk_mem_model %u\n"
                            "host_sync2 %u\nhost_dynamic_rendering %u\nhost_maintenance4 %u\n"
                            "host_robustness2_buf %u\nhost_robustness2_null %u\n",
                            (ef.host_core_lo & (1ull << 9)) ? 1u : 0u,
                            (ef.bridge_core_lo & (1ull << 9)) ? 1u : 0u,
                            (ef.host_vk11 & (1ull << 11)) ? 1u : 0u,
                            (ef.bridge_vk11 & (1ull << 11)) ? 1u : 0u,
                            (ef.host_vk12 & (1ull << 36)) ? 1u : 0u,
                            (ef.host_vk12 & (1ull << 37)) ? 1u : 0u,
                            (ef.host_vk12 & (1ull << 41)) ? 1u : 0u,
                            (ef.host_vk13 & (1ull << 9)) ? 1u : 0u,
                            (ef.host_vk13 & (1ull << 12)) ? 1u : 0u,
                            (ef.host_vk13 & (1ull << 14)) ? 1u : 0u,
                            (ef.host_rob2 & (1ull << 0)) ? 1u : 0u,
                            (ef.host_rob2 & (1ull << 2)) ? 1u : 0u);
            }
            std::puts("ok");
        }
        return !physical_handles.empty();
    }

    ~VulkanDaemon() override {
        // The process ends with it, and the driver frees what programs left behind, devices too.
        instance = VK_NULL_HANDLE;
    }

    static u64 read_handle(const u8* in, u32 in_size) {
        if (in_size < sizeof(u64)) return 0;
        u64 h = 0;
        std::memcpy(&h, in, sizeof(h));
        return h;
    }

#include "submit_host.inc"
#include "rendering_host.inc"
#include "compute_host.inc"
#include "transfer_host.inc"
#include "query_host.inc"
#include "dependency_host.inc"

    i32 on_query(Op op, const u8* in, u32 in_size, std::vector<u8>& out) override {
        out.clear();
        switch (op) {
        case Op::Event: return event_rpc({in, in_size}, out);
        case Op::Dependency: return dependency_rpc({in, in_size}, out);
        case Op::QueryPool: return query_pool({in, in_size}, out);
        case Op::TimelineCounter:
        case Op::TimelineSignal:
        case Op::TimelineWait: return timeline_rpc(op, {in, in_size}, out);
        case Op::SubmitBatch: return submit_batch({in, in_size}, out);
        case Op::Ping:
            return 0;
        case Op::GetInstanceVersion: {
            out.resize(sizeof(u32));
            std::memcpy(out.data(), &api_version, sizeof(u32));
            return 0;
        }
        case Op::EnumerateInstanceExtensions: {
            const size_t max_items = kMaxQueryBytes / sizeof(ExtensionPropertyPayload);
            const size_t count = std::min(instance_exts.size(), max_items);
            out.resize(count * sizeof(ExtensionPropertyPayload));
            for (size_t i = 0; i < count; ++i) {
                ExtensionPropertyPayload p{};
                std::strncpy(p.name, instance_exts[i].extensionName, sizeof(p.name) - 1);
                p.spec_version = instance_exts[i].specVersion;
                std::memcpy(out.data() + i * sizeof(p), &p, sizeof(p));
            }
            return 0;
        }
        case Op::EnumerateDeviceExtensions: {
            auto st = physicals.get(read_handle(in, in_size));
            if (!st) return -1;
            // Expose only device extensions implemented end-to-end by pntvk.
            std::vector<ExtensionPropertyPayload> exts;
            ExtensionPropertyPayload sw{};
            std::strncpy(sw.name, "VK_KHR_swapchain", sizeof(sw.name) - 1);
            sw.spec_version = 70;
            exts.push_back(sw);
            if (st->allowed_shader_draw_params) {
                ExtensionPropertyPayload sdp{};
                std::strncpy(sdp.name, VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME, sizeof(sdp.name) - 1);
                sdp.spec_version = VK_KHR_SHADER_DRAW_PARAMETERS_SPEC_VERSION;
                exts.push_back(sdp);
            }
            for (auto ext : kModernExtensions) {
                if (!(st->ext_features.bridge_ext_flags & ext.bit)) continue;
                ExtensionPropertyPayload e{};
                std::strncpy(e.name, ext.name, sizeof(e.name) - 1);
                e.spec_version = ext.spec_version;
                exts.push_back(e);
            }
            out.resize(exts.size() * sizeof(ExtensionPropertyPayload));
            std::memcpy(out.data(), exts.data(), out.size());
            return 0;
        }
        case Op::EnumeratePhysicalDevices: {
            out.resize(physical_handles.size() * sizeof(u64));
            if (!physical_handles.empty()) {
                std::memcpy(out.data(), physical_handles.data(), out.size());
            }
            return 0;
        }
        case Op::GetPhysicalDeviceProperties: {
            auto st = physicals.get(read_handle(in, in_size));
            if (!st) return -1;
            PhysicalDevicePropsPayload p{};
            p.api_version = std::min(st->props.apiVersion, kMaxExposedApiVersion);
            p.driver_version = st->props.driverVersion;
            p.vendor_id = st->props.vendorID;
            p.device_id = st->props.deviceID;
            p.device_type = static_cast<u32>(st->props.deviceType);
            p.max_image_dimension_2d = st->exposed_limits.maxImageDimension2D;
            p.max_bound_descriptor_sets = st->exposed_limits.maxBoundDescriptorSets;
            p.max_push_constants_size = st->exposed_limits.maxPushConstantsSize;
            p.min_uniform_buffer_offset_alignment = st->exposed_limits.minUniformBufferOffsetAlignment;
            p.min_storage_buffer_offset_alignment = st->exposed_limits.minStorageBufferOffsetAlignment;
            std::strncpy(p.device_name, st->props.deviceName, sizeof(p.device_name) - 1);
            std::memcpy(p.pipeline_cache_uuid, st->props.pipelineCacheUUID, sizeof(p.pipeline_cache_uuid));
            static_assert(sizeof(st->exposed_limits) == sizeof(p.limits));
            static_assert(sizeof(st->exposed_limits) == sizeof(abi::VkPhysicalDeviceLimits64));
            static_assert(alignof(decltype(st->exposed_limits)) == alignof(abi::VkPhysicalDeviceLimits64));
            static_assert(offsetof(VkPhysicalDeviceLimits, minMemoryMapAlignment) ==
                          offsetof(abi::VkPhysicalDeviceLimits64, minMemoryMapAlignment));
            static_assert(offsetof(VkPhysicalDeviceLimits, minTexelBufferOffsetAlignment) ==
                          offsetof(abi::VkPhysicalDeviceLimits64, minTexelBufferOffsetAlignment));
            static_assert(offsetof(VkPhysicalDeviceLimits, minUniformBufferOffsetAlignment) ==
                          offsetof(abi::VkPhysicalDeviceLimits64, minUniformBufferOffsetAlignment));
            static_assert(offsetof(VkPhysicalDeviceLimits, storageImageSampleCounts) ==
                          offsetof(abi::VkPhysicalDeviceLimits64, storageImageSampleCounts));
            static_assert(offsetof(VkPhysicalDeviceLimits, nonCoherentAtomSize) ==
                          offsetof(abi::VkPhysicalDeviceLimits64, nonCoherentAtomSize));
            std::memcpy(p.limits, &st->exposed_limits, sizeof(p.limits));
            out.resize(sizeof(p));
            std::memcpy(out.data(), &p, sizeof(p));
            return 0;
        }
        case Op::GetPhysicalDeviceQueueFamilies: {
            auto st = physicals.get(read_handle(in, in_size));
            if (!st) return -1;
            const size_t max_items = kMaxQueryBytes / sizeof(QueueFamilyPropsPayload);
            const size_t count = std::min(st->queues.size(), max_items);
            out.resize(count * sizeof(QueueFamilyPropsPayload));
            for (size_t i = 0; i < count; ++i) {
                QueueFamilyPropsPayload p{};
                // Only graphics families can be selected by this single-queue bridge.
                p.queue_flags = st->queues[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT);
                if (p.queue_flags & VK_QUEUE_GRAPHICS_BIT) p.queue_flags |= st->queues[i].queueFlags & VK_QUEUE_COMPUTE_BIT;
                p.queue_count = std::min<u32>(st->queues[i].queueCount, 1u);
                p.timestamp_valid_bits = st->timestamp_bits(i);
                p.min_image_transfer_granularity[0] = st->queues[i].minImageTransferGranularity.width;
                p.min_image_transfer_granularity[1] = st->queues[i].minImageTransferGranularity.height;
                p.min_image_transfer_granularity[2] = st->queues[i].minImageTransferGranularity.depth;
                std::memcpy(out.data() + i * sizeof(p), &p, sizeof(p));
            }
            return 0;
        }
        case Op::GetPhysicalDeviceMemoryProperties: {
            auto st = physicals.get(read_handle(in, in_size));
            if (!st) return -1;
            MemoryPropertiesPayload p{};
            p.memory_type_count = std::min<u32>(st->memory.memoryTypeCount, kMaxMemoryTypes);
            p.memory_heap_count = std::min<u32>(st->memory.memoryHeapCount, kMaxMemoryHeaps);
            for (u32 i = 0; i < p.memory_type_count; ++i) {
                p.memory_types[i].property_flags = st->memory.memoryTypes[i].propertyFlags;
                p.memory_types[i].heap_index = st->memory.memoryTypes[i].heapIndex;
            }
            for (u32 i = 0; i < p.memory_heap_count; ++i) {
                p.memory_heaps[i].size = st->memory.memoryHeaps[i].size;
                p.memory_heaps[i].flags = st->memory.memoryHeaps[i].flags;
            }
            out.resize(sizeof(p));
            std::memcpy(out.data(), &p, sizeof(p));
            return 0;
        }
        case Op::GetPhysicalDeviceFeatures: {
            auto st = physicals.get(read_handle(in, in_size));
            if (!st) return -1;
            PhysicalDeviceFeaturesPayload p{};
            p.bitmask_lo = st->allowed_features_lo;
            p.bitmask_hi = 0;
            out.resize(sizeof(p));
            std::memcpy(out.data(), &p, sizeof(p));
            return 0;
        }
        case Op::GetPhysicalDeviceFeaturesExt: {
            auto st = physicals.get(read_handle(in, in_size));
            if (!st) return -1;
            out.resize(sizeof(st->ext_features));
            std::memcpy(out.data(), &st->ext_features, sizeof(st->ext_features));
            return 0;
        }
        case Op::GetPhysicalDeviceFormatProperties: {
            if (in_size < sizeof(FormatPropertiesReq)) return -1;
            FormatPropertiesReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = physicals.get(req.physical_device);
            if (!st) return -1;
            VkFormatProperties fp{};
            vkGetPhysicalDeviceFormatProperties(st->device, static_cast<VkFormat>(req.format), &fp);
            FormatPropertiesPayload p{};
            p.linear_tiling_features = fp.linearTilingFeatures;
            p.optimal_tiling_features = fp.optimalTilingFeatures;
            p.buffer_features = fp.bufferFeatures;
            out.resize(sizeof(p));
            std::memcpy(out.data(), &p, sizeof(p));
            return 0;
        }
        case Op::GetPhysicalDeviceImageFormatProperties: {
            if (in_size < sizeof(ImageFormatPropertiesReq)) return -1;
            ImageFormatPropertiesReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = physicals.get(req.physical_device);
            if (!st) return -1;
            VkImageFormatProperties ifp{};
            const VkResult r = vkGetPhysicalDeviceImageFormatProperties(
                st->device, static_cast<VkFormat>(req.format), static_cast<VkImageType>(req.type),
                static_cast<VkImageTiling>(req.tiling), static_cast<VkImageUsageFlags>(req.usage),
                static_cast<VkImageCreateFlags>(req.flags), &ifp);
            ImageFormatPropertiesPayload p{};
            p.vk_result = static_cast<i32>(r);
            if (r == VK_SUCCESS) {
                p.max_width = ifp.maxExtent.width;
                p.max_height = ifp.maxExtent.height;
                p.max_depth = ifp.maxExtent.depth;
                p.max_mip_levels = ifp.maxMipLevels;
                p.max_array_layers = ifp.maxArrayLayers;
                p.sample_counts = ifp.sampleCounts;
                p.max_resource_size = ifp.maxResourceSize;
            }
            out.resize(sizeof(p));
            std::memcpy(out.data(), &p, sizeof(p));
            return 0;
        }
        case Op::GetPhysicalDeviceSurfaceSupport: {
            if (in_size < sizeof(SurfaceSupportReq)) return -1;
            SurfaceSupportReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto pd = physicals.get(req.physical_device);
            auto surf = surfaces.get(req.surface);
            if (!pd || !surf || req.queue_family_index >= pd->queues.size()) return -1;
            const u32 supported = (pd->queues[req.queue_family_index].queueFlags & VK_QUEUE_GRAPHICS_BIT) ? 1u : 0u;
            out.resize(sizeof(supported));
            std::memcpy(out.data(), &supported, sizeof(supported));
            return 0;
        }
        case Op::GetPhysicalDeviceSurfaceFormats: {
            auto st = physicals.get(read_handle(in, in_size));
            if (!st) return -1;
            const size_t bytes = st->surface_formats.size() * sizeof(SurfaceFormatPayload);
            out.resize(bytes);
            if (bytes) std::memcpy(out.data(), st->surface_formats.data(), bytes);
            return 0;
        }
        case Op::CreateDevice: {
            if (in_size < sizeof(CreateDeviceReq)) return -1;
            CreateDeviceReq req{};
            std::memcpy(&req, in, sizeof(req));
            CreateDeviceReply rep{};
            auto send_rep = [&]() -> i32 {
                out.resize(sizeof(rep));
                std::memcpy(out.data(), &rep, sizeof(rep));
                return 0;
            };
            auto pd = physicals.get(req.physical_device);
            if (!pd || pd->queues.empty()) {
                rep.vk_result = VK_ERROR_INITIALIZATION_FAILED;
                return send_rep();
            }
            if (req.ext_count > kMaxRequestedDeviceExtensions) {
                rep.vk_result = VK_ERROR_EXTENSION_NOT_PRESENT;
                return send_rep();
            }
            bool req_swapchain_ext = false;
            bool req_sdp_ext = false;
            u64 requested = 0;
            for (u32 i = 0; i < req.ext_count; ++i) {
                const char* name = req.exts[i];
                if (!std::memchr(name, '\0', kMaxNameBytes)) {
                    rep.vk_result = VK_ERROR_EXTENSION_NOT_PRESENT;
                    return send_rep();
                }
                if (std::strcmp(name, "VK_KHR_swapchain") == 0) {
                    if (req_swapchain_ext) {
                        rep.vk_result = VK_ERROR_EXTENSION_NOT_PRESENT;
                        return send_rep();
                    }
                    req_swapchain_ext = true;
                } else if (std::strcmp(name, VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME) == 0 &&
                           pd->allowed_shader_draw_params) {
                    if (req_sdp_ext) {
                        rep.vk_result = VK_ERROR_EXTENSION_NOT_PRESENT;
                        return send_rep();
                    }
                    req_sdp_ext = true;
                } else {
                    u64 bit = 0;
                    for (auto ext : kModernExtensions) {
                        if (!std::strcmp(name, ext.name)) bit = ext.bit;
                    }
                    if ((pd->ext_features.bridge_ext_flags & bit) && !(requested & bit)) {
                        requested |= bit;
                        continue;
                    }
                    rep.vk_result = VK_ERROR_EXTENSION_NOT_PRESENT;
                    return send_rep();
                }
            }
            u32 qfam = req.queue_family_index;
            if (qfam >= pd->queues.size()) {
                rep.vk_result = VK_ERROR_INITIALIZATION_FAILED;
                return send_rep();
            }
            const u32 qcount = req.queue_count ? req.queue_count : 1u;
            if (qcount != 1u || qcount > pd->queues[qfam].queueCount ||
                !(pd->queues[qfam].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                rep.vk_result = VK_ERROR_FEATURE_NOT_PRESENT;
                return send_rep();
            }
            if ((req.enabled_ext_flags & ~pd->ext_features.bridge_ext_flags) ||
                ((req.enabled_ext_flags & (kMemoryScope | kMemoryChains)) && !(req.enabled_ext_flags & kMemoryModel))) {
                rep.vk_result = VK_ERROR_FEATURE_NOT_PRESENT;
                return send_rep();
            }
            const bool enable_sdp = req_sdp_ext || ((req.enabled_ext_flags & kExtFeatShaderDrawParameters) != 0);
            if (enable_sdp && !pd->allowed_shader_draw_params) {
                rep.vk_result = VK_ERROR_FEATURE_NOT_PRESENT;
                return send_rep();
            }
            VkPhysicalDeviceFeatures enabled_features{};
            const VkPhysicalDeviceFeatures* features_ptr = nullptr;
            if (req.has_features) {
                if (req.enabled_features_hi != 0 || (req.enabled_features_lo & ~pd->allowed_features_lo) != 0) {
                    rep.vk_result = VK_ERROR_FEATURE_NOT_PRESENT;
                    return send_rep();
                }
                auto* dst = reinterpret_cast<VkBool32*>(&enabled_features);
                for (u32 i = 0; i < 55; ++i) {
                    dst[i] = (req.enabled_features_lo & (1ull << i)) ? VK_TRUE : VK_FALSE;
                }
                features_ptr = &enabled_features;
            }
            const float prio = 1.0f;
            VkDeviceQueueCreateInfo qci{};
            qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
            qci.queueFamilyIndex = qfam;
            qci.queueCount = 1;
            qci.pQueuePriorities = &prio;
            VkDeviceCreateInfo dci{};
            dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
            dci.queueCreateInfoCount = 1;
            dci.pQueueCreateInfos = &qci;
            dci.pEnabledFeatures = features_ptr;
            const u64 enabled = req.enabled_ext_flags;
            const char* host_exts[6]{};
            dci.ppEnabledExtensionNames = host_exts;
            auto enable = [&](auto& feature, const char* extension, u32 promoted) {
                feature.pNext = const_cast<void*>(dci.pNext);
                dci.pNext = &feature;
                if (pd->host_api_version < promoted) host_exts[dci.enabledExtensionCount++] = extension;
            };
            VkPhysicalDeviceShaderDrawParametersFeatures sdp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES, nullptr, VK_TRUE};
            if (enable_sdp) {
                if (pd->host_api_version >= VK_API_VERSION_1_1)
                    enable(sdp, "VK_KHR_shader_draw_parameters", VK_API_VERSION_1_1);
                else host_exts[dci.enabledExtensionCount++] = "VK_KHR_shader_draw_parameters";
            }
            VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, nullptr, VK_TRUE};
            VkPhysicalDeviceHostQueryResetFeatures reset{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES, nullptr, VK_TRUE};
            VkPhysicalDeviceVulkanMemoryModelFeatures model{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES,
                nullptr, VK_TRUE, bool(enabled & kMemoryScope), bool(enabled & kMemoryChains)};
            VkPhysicalDeviceSynchronization2Features sync{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES, nullptr, VK_TRUE};
            if (enabled & kTimeline) enable(timeline, "VK_KHR_timeline_semaphore", VK_API_VERSION_1_2);
            if (enabled & kHostReset) enable(reset, "VK_EXT_host_query_reset", VK_API_VERSION_1_2);
            if (enabled & kMemoryModel) enable(model, "VK_KHR_vulkan_memory_model", VK_API_VERSION_1_2);
            VkPhysicalDeviceDynamicRenderingFeatures rendering{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, nullptr, VK_TRUE};
            if (enabled & kRendering) enable(rendering, "VK_KHR_dynamic_rendering", VK_API_VERSION_1_3);
            if (enabled & kSync2) enable(sync, "VK_KHR_synchronization2", VK_API_VERSION_1_3);
            VkDevice dev = VK_NULL_HANDLE;
            const VkResult vr = vkCreateDevice(pd->device, &dci, nullptr, &dev);
            if (vr != VK_SUCCESS || dev == VK_NULL_HANDLE) {
                rep.vk_result = vr != VK_SUCCESS ? static_cast<i32>(vr) : static_cast<i32>(VK_ERROR_INITIALIZATION_FAILED);
                return send_rep();
            }
            auto st = std::make_shared<LogicalDeviceState>();
            st->device = dev;
            st->queue_family = qfam;
            st->enabled = enabled;
            st->limits = pd->exposed_limits;
            st->gpu = pd->device;
            st->compute = pd->queues[qfam].queueFlags & VK_QUEUE_COMPUTE_BIT;
            if (enabled & kRendering) {
                VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &st->resolve};
                vkGetPhysicalDeviceProperties2(pd->device, &props);
            }
            st->timestamp_bits = pd->timestamp_bits(qfam);
            st->precise = enabled_features.occlusionQueryPrecise;
            st->statistics = enabled_features.pipelineStatisticsQuery;
            auto load = [&](auto& fn, const char* core, const char* ext, u32 promoted) {
                fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(
                    vkGetDeviceProcAddr(dev, pd->host_api_version >= promoted ? core : ext));
                return fn != nullptr;
            };
            auto& f = st->fn;
            if (((enabled & kTimeline) &&
                 (!load(f.counter, "vkGetSemaphoreCounterValue", "vkGetSemaphoreCounterValueKHR", VK_API_VERSION_1_2) ||
                  !load(f.wait, "vkWaitSemaphores", "vkWaitSemaphoresKHR", VK_API_VERSION_1_2) ||
                  !load(f.signal, "vkSignalSemaphore", "vkSignalSemaphoreKHR", VK_API_VERSION_1_2))) ||
                ((enabled & kRendering) &&
                 (!load(f.begin_rendering, "vkCmdBeginRendering", "vkCmdBeginRenderingKHR", VK_API_VERSION_1_3) ||
                  !load(f.end_rendering, "vkCmdEndRendering", "vkCmdEndRenderingKHR", VK_API_VERSION_1_3))) ||
                ((enabled & kHostReset) && !load(f.reset, "vkResetQueryPool", "vkResetQueryPoolEXT", VK_API_VERSION_1_2)) ||
                ((enabled & kSync2) &&
                 (!load(f.submit, "vkQueueSubmit2", "vkQueueSubmit2KHR", VK_API_VERSION_1_3) ||
                  !load(f.barrier, "vkCmdPipelineBarrier2", "vkCmdPipelineBarrier2KHR", VK_API_VERSION_1_3) ||
                  !load(f.timestamp, "vkCmdWriteTimestamp2", "vkCmdWriteTimestamp2KHR", VK_API_VERSION_1_3) ||
                  !load(f.set_event, "vkCmdSetEvent2", "vkCmdSetEvent2KHR", VK_API_VERSION_1_3) ||
                  !load(f.reset_event, "vkCmdResetEvent2", "vkCmdResetEvent2KHR", VK_API_VERSION_1_3) ||
                  !load(f.wait_events, "vkCmdWaitEvents2", "vkCmdWaitEvents2KHR", VK_API_VERSION_1_3)))) {
                vkDestroyDevice(dev, nullptr);
                rep.vk_result = VK_ERROR_FEATURE_NOT_PRESENT;
                return send_rep();
            }
            st->max_image_dim_2d = pd->exposed_limits.maxImageDimension2D ? pd->exposed_limits.maxImageDimension2D : 4096u;
            st->multi_draw_indirect = (req.has_features && (req.enabled_features_lo & (1ull << 9)) != 0);
            st->shader_draw_parameters = enable_sdp;
            st->max_draw_indirect_count = st->multi_draw_indirect ? pd->exposed_limits.maxDrawIndirectCount : 1u;
            st->memory = pd->memory;
            st->surface_formats = pd->surface_formats;
            vkGetDeviceQueue(dev, qfam, 0, &st->queue);
            const u64 dh = devices.insert(std::move(st));
            if (!dh) {
                vkDestroyDevice(dev, nullptr);
                rep.vk_result = VK_ERROR_OUT_OF_HOST_MEMORY;
                return send_rep();
            }
            rep.vk_result = VK_SUCCESS;
            rep.queue_family_index = qfam;
            rep.device = dh;
            return send_rep();
        }
        case Op::DestroyDevice: {
            const u64 dh = read_handle(in, in_size);
            auto st = devices.get(dh);
            if (!st) return -1;
            devices.erase(dh);
            if (st->device != VK_NULL_HANDLE) {
                vkDeviceWaitIdle(st->device);
                auto owned = [dh](const auto& o) { return o.owner_device == dh; };
                for (auto& sw : swapchains.take_if(owned)) destroy_swapchain_present(*sw);
                (void)command_buffers.take_if(owned);
                (void)descriptor_sets.take_if(owned);
                for (auto& dp : descriptor_pools.take_if(owned)) vkDestroyDescriptorPool(dp->device, dp->pool, nullptr);
                for (auto& dsl : descriptor_set_layouts.take_if(owned))
                    vkDestroyDescriptorSetLayout(dsl->device, dsl->layout, nullptr);
                for (auto& smp : samplers.take_if(owned)) vkDestroySampler(smp->device, smp->sampler, nullptr);
                for (auto& p : command_pools.take_if(owned)) vkDestroyCommandPool(p->device, p->pool, nullptr);
                for (auto& pl : pipelines.take_if(owned)) vkDestroyPipeline(pl->device, pl->pipeline, nullptr);
                for (auto& lo : pipeline_layouts.take_if(owned)) vkDestroyPipelineLayout(lo->device, lo->layout, nullptr);
                for (auto& fb : framebuffers.take_if(owned)) vkDestroyFramebuffer(fb->device, fb->fb, nullptr);
                for (auto& rp : render_passes.take_if(owned)) vkDestroyRenderPass(rp->device, rp->rp, nullptr);
                for (auto& iv : image_views.take_if(owned)) vkDestroyImageView(iv->device, iv->view, nullptr);
                for (auto& im : images.take_if(owned)) vkDestroyImage(im->device, im->image, nullptr);
                for (auto& v : buffer_views.take_if(owned)) vkDestroyBufferView(st->device, v->view, nullptr);
                for (auto& b : buffers.take_if(owned)) vkDestroyBuffer(b->device, b->buffer, nullptr);
                for (auto& sh : shaders.take_if(owned)) vkDestroyShaderModule(sh->device, sh->module, nullptr);
                for (auto& e : events.take_if(owned)) vkDestroyEvent(st->device, e->event, nullptr);
                for (auto& q : queries.take_if(owned)) vkDestroyQueryPool(st->device, q->pool, nullptr);
                for (auto& f : fences.take_if(owned)) vkDestroyFence(f->device, f->fence, nullptr);
                for (auto& s : semaphores.take_if(owned)) vkDestroySemaphore(s->device, s->semaphore, nullptr);
                for (auto& m : memories.take_if(owned)) vkFreeMemory(m->device, m->memory, nullptr);
                vkDestroyDevice(st->device, nullptr);
            }
            return 0;
        }
        case Op::DeviceWaitIdle: {
            auto st = devices.get(read_handle(in, in_size));
            if (!st || st->device == VK_NULL_HANDLE) return -1;
            return vkDeviceWaitIdle(st->device) == VK_SUCCESS ? 0 : -1;
        }
        case Op::QueueWaitIdle: {
            auto st = devices.get(read_handle(in, in_size));
            if (!st || st->queue == VK_NULL_HANDLE) return -1;
            return vkQueueWaitIdle(st->queue) == VK_SUCCESS ? 0 : -1;
        }
        case Op::RunTriangleTest: {
            const u64 ph = in_size >= sizeof(u64) ? read_handle(in, in_size)
                                                  : (physical_handles.empty() ? 0 : physical_handles[0]);
            auto pd = physicals.get(ph);
            if (!pd) return -1;
            TriangleTestPayload res{};
            (void)run_triangle_test(pd->device, &res);
            out.resize(sizeof(res));
            std::memcpy(out.data(), &res, sizeof(res));
            return 0;
        }
        case Op::CreateShaderModule: {
            if (in_size < sizeof(CreateShaderModuleReq)) return -1;
            CreateShaderModuleReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev || req.code_size < 20 || (req.code_size & 3u) != 0) return -1;
            if (sizeof(req) + req.code_size > in_size) return -1;
            u32 magic = 0;
            std::memcpy(&magic, in + sizeof(req), sizeof(magic));
            if (magic != 0x07230203u) return -1;
            VkShaderModuleCreateInfo smci{};
            smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            smci.codeSize = req.code_size;
            smci.pCode = reinterpret_cast<const uint32_t*>(in + sizeof(req));
            VkShaderModule mod = VK_NULL_HANDLE;
            if (vkCreateShaderModule(dev->device, &smci, nullptr, &mod) != VK_SUCCESS || mod == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<ShaderModuleState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->module = mod;
            const u64 h = shaders.insert(std::move(st));
            if (!h) {
                vkDestroyShaderModule(dev->device, mod, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroyShaderModule: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = shaders.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            shaders.erase(req.handle);
            if (st->module != VK_NULL_HANDLE) vkDestroyShaderModule(st->device, st->module, nullptr);
            return 0;
        }
        case Op::CreateBuffer: {
            if (in_size < sizeof(CreateBufferReq)) return -1;
            CreateBufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev || !req.size) return -1;
            VkBufferCreateInfo bci{};
            bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bci.size = req.size;
            bci.usage = req.usage;
            bci.sharingMode = static_cast<VkSharingMode>(req.sharing_mode);
            VkBuffer buf = VK_NULL_HANDLE;
            if (vkCreateBuffer(dev->device, &bci, nullptr, &buf) != VK_SUCCESS || buf == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<BufferState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->buffer = buf;
            st->size = req.size;
            st->usage = req.usage;
            const u64 h = buffers.insert(std::move(st));
            if (!h) {
                vkDestroyBuffer(dev->device, buf, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroyBuffer: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = buffers.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            buffers.erase(req.handle);
            if (st->buffer != VK_NULL_HANDLE) vkDestroyBuffer(st->device, st->buffer, nullptr);
            return 0;
        }
        case Op::GetBufferMemoryRequirements: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = buffers.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            VkMemoryRequirements mr{};
            vkGetBufferMemoryRequirements(st->device, st->buffer, &mr);
            MemoryRequirementsPayload p{};
            p.size = mr.size;
            p.alignment = mr.alignment;
            p.memory_type_bits = mr.memoryTypeBits;
            out.resize(sizeof(p));
            std::memcpy(out.data(), &p, sizeof(p));
            return 0;
        }
        case Op::AllocateMemory: {
            if (in_size < sizeof(AllocateMemoryReq)) return -1;
            AllocateMemoryReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev || !req.size || req.size > kMaxMemoryMapBytes) return -1;
            VkMemoryAllocateInfo mai{};
            mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            mai.allocationSize = req.size;
            mai.memoryTypeIndex = req.memory_type_index;
            VkDeviceMemory mem = VK_NULL_HANDLE;
            if (vkAllocateMemory(dev->device, &mai, nullptr, &mem) != VK_SUCCESS || mem == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<MemoryState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->memory = mem;
            st->size = req.size;
            const u64 h = memories.insert(std::move(st));
            if (!h) {
                vkFreeMemory(dev->device, mem, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::FreeMemory: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = memories.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            memories.erase(req.handle);
            if (st->memory != VK_NULL_HANDLE) vkFreeMemory(st->device, st->memory, nullptr);
            return 0;
        }
        case Op::BindBufferMemory: {
            if (in_size < sizeof(BindBufferMemoryReq)) return -1;
            BindBufferMemoryReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto bst = buffers.get(req.buffer);
            auto mst = memories.get(req.memory);
            if (!bst || !mst || bst->owner_device != req.device || mst->owner_device != req.device) return -1;
            if (req.offset > mst->size) return -1;
            return vkBindBufferMemory(bst->device, bst->buffer, mst->memory, req.offset) == VK_SUCCESS ? 0 : -1;
        }
        case Op::CreateImage: {
            if (in_size < sizeof(CreateImageReq)) return -1;
            CreateImageReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev || !req.width || !req.height || !req.depth || !req.mip_levels || !req.array_layers) return -1;
            VkImageCreateInfo ici{};
            ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            ici.imageType = static_cast<VkImageType>(req.image_type);
            ici.format = static_cast<VkFormat>(req.format);
            ici.extent = {req.width, req.height, req.depth};
            ici.mipLevels = req.mip_levels;
            ici.arrayLayers = req.array_layers;
            ici.samples = static_cast<VkSampleCountFlagBits>(req.samples ? req.samples : 1);
            ici.tiling = static_cast<VkImageTiling>(req.tiling);
            ici.usage = req.usage;
            ici.sharingMode = static_cast<VkSharingMode>(req.sharing_mode);
            ici.initialLayout = static_cast<VkImageLayout>(req.initial_layout);
            VkImage img = VK_NULL_HANDLE;
            if (vkCreateImage(dev->device, &ici, nullptr, &img) != VK_SUCCESS || img == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<ImageState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->image = img;
            st->width = ici.extent.width;
            st->height = ici.extent.height;
            st->samples = ici.samples;
            st->usage = ici.usage;
            st->levels = req.mip_levels;
            st->layers = req.array_layers;
            const u64 h = images.insert(std::move(st));
            if (!h) {
                vkDestroyImage(dev->device, img, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroyImage: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = images.get(req.handle);
            if (!st || st->owner_device != req.device || st->swapchain_id != 0) return -1;
            images.erase(req.handle);
            if (st->image != VK_NULL_HANDLE) vkDestroyImage(st->device, st->image, nullptr);
            return 0;
        }
        case Op::GetImageMemoryRequirements: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = images.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            VkMemoryRequirements mr{};
            vkGetImageMemoryRequirements(st->device, st->image, &mr);
            MemoryRequirementsPayload p{};
            p.size = mr.size;
            p.alignment = mr.alignment;
            p.memory_type_bits = mr.memoryTypeBits;
            out.resize(sizeof(p));
            std::memcpy(out.data(), &p, sizeof(p));
            return 0;
        }
        case Op::BindImageMemory: {
            if (in_size < sizeof(BindImageMemoryReq)) return -1;
            BindImageMemoryReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto ist = images.get(req.image);
            auto mst = memories.get(req.memory);
            if (!ist || !mst || ist->owner_device != req.device || mst->owner_device != req.device) return -1;
            if (req.offset > mst->size) return -1;
            return vkBindImageMemory(ist->device, ist->image, mst->memory, req.offset) == VK_SUCCESS ? 0 : -1;
        }
        case Op::CreateImageView: {
            if (in_size < sizeof(CreateImageViewReq)) return -1;
            CreateImageViewReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto ist = images.get(req.image);
            if (!ist || ist->owner_device != req.device) return -1;
            VkImageViewCreateInfo ivci{};
            ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            ivci.image = ist->image;
            ivci.viewType = static_cast<VkImageViewType>(req.view_type);
            ivci.format = static_cast<VkFormat>(req.format);
            ivci.subresourceRange = {req.aspect_mask, req.base_mip_level, req.level_count,
                                     req.base_array_layer, req.layer_count};
            VkImageView view = VK_NULL_HANDLE;
            if (vkCreateImageView(ist->device, &ivci, nullptr, &view) != VK_SUCCESS || view == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<ImageViewState>();
            st->owner_device = req.device;
            st->device = ist->device;
            st->view = view;
            st->info = ivci;
            st->image = req.image;
            const u64 h = image_views.insert(std::move(st));
            if (!h) {
                vkDestroyImageView(ist->device, view, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroyImageView: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = image_views.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            image_views.erase(req.handle);
            if (st->view != VK_NULL_HANDLE) vkDestroyImageView(st->device, st->view, nullptr);
            return 0;
        }
        case Op::CreateFence: {
            if (in_size < sizeof(CreateFenceReq)) return -1;
            CreateFenceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev) return -1;
            VkFenceCreateInfo fci{};
            fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            fci.flags = req.flags;
            VkFence f = VK_NULL_HANDLE;
            if (vkCreateFence(dev->device, &fci, nullptr, &f) != VK_SUCCESS || f == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<FenceState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->fence = f;
            const u64 h = fences.insert(std::move(st));
            if (!h) {
                vkDestroyFence(dev->device, f, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroyFence: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = fences.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            fences.erase(req.handle);
            if (st->fence != VK_NULL_HANDLE) vkDestroyFence(st->device, st->fence, nullptr);
            return 0;
        }
        case Op::GetFenceStatus: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = fences.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            const i32 status = static_cast<i32>(vkGetFenceStatus(st->device, st->fence));
            out.resize(sizeof(i32));
            std::memcpy(out.data(), &status, sizeof(status));
            return 0;
        }
        case Op::WaitForFences: {
            if (in_size < sizeof(WaitFenceReq)) return -1;
            WaitFenceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = fences.get(req.fence);
            if (!st || st->owner_device != req.device) return -1;
            const i32 res = static_cast<i32>(vkWaitForFences(st->device, 1, &st->fence, VK_TRUE, req.timeout_ns));
            out.resize(sizeof(i32));
            std::memcpy(out.data(), &res, sizeof(res));
            return 0;
        }
        case Op::ResetFences: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = fences.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            return vkResetFences(st->device, 1, &st->fence) == VK_SUCCESS ? 0 : -1;
        }
        case Op::CreateSemaphore: {
            wire::SemCreate req{};
            if (in_size != sizeof(req)) return -1;
            std::memcpy(&req, in, sizeof(req));
            const u64 dh = req.device;
            auto dev = devices.get(dh);
            if (!dev) return -1;
            VkSemaphoreCreateInfo sci{};
            sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            if (req.timeline > 1 || (req.timeline && !dev->fn.counter)) return -1;
            VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr,
                                           VK_SEMAPHORE_TYPE_TIMELINE, req.initial};
            if (req.timeline) sci.pNext = &type;
            VkSemaphore sem = VK_NULL_HANDLE;
            if (vkCreateSemaphore(dev->device, &sci, nullptr, &sem) != VK_SUCCESS || sem == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<SemaphoreState>();
            st->owner_device = dh;
            st->device = dev->device;
            st->semaphore = sem;
            st->timeline = req.timeline;
            const u64 h = semaphores.insert(std::move(st));
            if (!h) {
                vkDestroySemaphore(dev->device, sem, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroySemaphore: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = semaphores.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            semaphores.erase(req.handle);
            if (st->semaphore != VK_NULL_HANDLE) vkDestroySemaphore(st->device, st->semaphore, nullptr);
            return 0;
        }
        case Op::CreateCommandPool: {
            if (in_size < sizeof(CreateCommandPoolReq)) return -1;
            CreateCommandPoolReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev) return -1;
            VkCommandPoolCreateInfo cpci{};
            cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            cpci.queueFamilyIndex = req.queue_family_index;
            cpci.flags = req.flags;
            VkCommandPool pool = VK_NULL_HANDLE;
            if (vkCreateCommandPool(dev->device, &cpci, nullptr, &pool) != VK_SUCCESS || pool == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<CommandPoolState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->pool = pool;
            const u64 h = command_pools.insert(std::move(st));
            if (!h) {
                vkDestroyCommandPool(dev->device, pool, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroyCommandPool: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = command_pools.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            command_pools.erase(req.handle);
            (void)command_buffers.take_if([&](const CommandBufferState& c) { return c.pool == st->pool; });  // they go with it
            if (st->pool != VK_NULL_HANDLE) vkDestroyCommandPool(st->device, st->pool, nullptr);
            return 0;
        }
        case Op::ResetCommandPool: {
            if (in_size < sizeof(ResetCommandPoolReq)) return -1;
            ResetCommandPoolReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = command_pools.get(req.pool);
            if (!st || st->owner_device != req.device) return -1;
            if (vkResetCommandPool(st->device, st->pool, req.flags) != VK_SUCCESS) return -1;
            ++st->reset_gen;
            return 0;
        }
        case Op::CreateRenderPass: {
            if (in_size < sizeof(CreateRenderPassReq)) return -1;
            CreateRenderPassReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev) return -1;
            VkAttachmentDescription att{};
            att.format = static_cast<VkFormat>(req.color_format);
            att.samples = VK_SAMPLE_COUNT_1_BIT;
            att.loadOp = static_cast<VkAttachmentLoadOp>(req.load_op);
            att.storeOp = static_cast<VkAttachmentStoreOp>(req.store_op);
            att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            att.initialLayout = sanitize_layout(static_cast<VkImageLayout>(req.initial_layout));
            att.finalLayout = sanitize_layout(static_cast<VkImageLayout>(req.final_layout));
            VkAttachmentReference cref{0, static_cast<VkImageLayout>(req.attachment_layout)};
            VkSubpassDescription sub{};
            sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sub.colorAttachmentCount = 1;
            sub.pColorAttachments = &cref;
            VkRenderPassCreateInfo rci{};
            rci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
            rci.attachmentCount = 1;
            rci.pAttachments = &att;
            rci.subpassCount = 1;
            rci.pSubpasses = &sub;
            VkRenderPass rp = VK_NULL_HANDLE;
            if (vkCreateRenderPass(dev->device, &rci, nullptr, &rp) != VK_SUCCESS || rp == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<RenderPassState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->rp = rp;
            st->final_layout = att.finalLayout;
            const u64 h = render_passes.insert(std::move(st));
            if (!h) { vkDestroyRenderPass(dev->device, rp, nullptr); return -1; }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroyRenderPass: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = render_passes.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            render_passes.erase(req.handle);
            vkDestroyRenderPass(st->device, st->rp, nullptr);
            return 0;
        }
        case Op::CreateFramebuffer: {
            if (in_size < sizeof(CreateFramebufferReq)) return -1;
            CreateFramebufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto rps = render_passes.get(req.render_pass);
            auto ivs = image_views.get(req.color_view);
            if (!rps || !ivs || rps->owner_device != req.device || ivs->owner_device != req.device) return -1;
            if (!ivs->image || !images.get(ivs->image)) return -1;
            if (!req.width || !req.height || !req.layers) return -1;
            VkFramebufferCreateInfo fci{};
            fci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            fci.renderPass = rps->rp;
            fci.attachmentCount = 1;
            fci.pAttachments = &ivs->view;
            fci.width = req.width;
            fci.height = req.height;
            fci.layers = req.layers;
            VkFramebuffer fb = VK_NULL_HANDLE;
            if (vkCreateFramebuffer(rps->device, &fci, nullptr, &fb) != VK_SUCCESS || fb == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<FramebufferState>();
            st->owner_device = req.device;
            st->device = rps->device;
            st->fb = fb;
            st->color_image = ivs->image;
            const u64 h = framebuffers.insert(std::move(st));
            if (!h) { vkDestroyFramebuffer(rps->device, fb, nullptr); return -1; }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroyFramebuffer: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = framebuffers.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            framebuffers.erase(req.handle);
            vkDestroyFramebuffer(st->device, st->fb, nullptr);
            return 0;
        }
        case Op::CmdPushConstants: {
            if (in_size != sizeof(PushReq)) return -1;
            PushReq q{};
            std::memcpy(&q, in, sizeof(q));
            auto cs = command_buffers.get(q.cmd);
            auto lo = pipeline_layouts.get(q.layout);
            const auto& r = q.range;
            if (!cs || !cs->recording || !lo || cs->owner_device != q.device || lo->owner_device != q.device || !r.valid()) return -1;
            u32 covered = 0;
            for (auto range : lo->ranges) {
                if (range.offset >= r.offset + r.size || r.offset >= range.offset + range.size) continue;
                if ((range.stageFlags & ~r.stages) || r.offset < range.offset ||
                    r.offset + r.size > range.offset + range.size) return -1;
                covered |= range.stageFlags;
            }
            if (covered != r.stages) return -1;
            vkCmdPushConstants(cs->cmd, lo->layout, r.stages, r.offset, r.size, q.data);
            return reply(out, VK_SUCCESS);
        }
        case Op::CreatePipelineLayout: {
            std::vector<VkPushConstantRange> ranges;
            if (in_size != sizeof(u64) && in_size != sizeof(CreatePipelineLayoutReq)) return -1;
            u64 dh = 0;
            std::vector<VkDescriptorSetLayout> set_layouts;
            if (in_size >= sizeof(CreatePipelineLayoutReq)) {
                CreatePipelineLayoutReq req{};
                std::memcpy(&req, in, sizeof(req));
                if (req.set_layout_count > kMaxPipelineDescriptorSetLayouts) return -1;
                dh = req.device;
                if (req.range_count > kPushRanges) return -1;
                u32 used = 0;
                for (u32 i = 0; i < req.range_count; ++i) {
                    auto r = req.ranges[i];
                    if (!r.valid() || (used & r.stages)) return -1;
                    used |= r.stages;
                    ranges.push_back({r.stages, r.offset, r.size});
                }
                set_layouts.reserve(req.set_layout_count);
                for (u32 i = 0; i < req.set_layout_count; ++i) {
                    auto ls = descriptor_set_layouts.get(req.set_layouts[i]);
                    if (!ls || ls->owner_device != dh) return -1;
                    set_layouts.push_back(ls->layout);
                }
            } else {
                dh = read_handle(in, in_size);
            }
            auto dev = devices.get(dh);
            if (!dev) return -1;
            VkPipelineLayoutCreateInfo lci{};
            lci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            lci.pushConstantRangeCount = static_cast<u32>(ranges.size());
            lci.pPushConstantRanges = ranges.data();
            lci.setLayoutCount = static_cast<u32>(set_layouts.size());
            lci.pSetLayouts = set_layouts.empty() ? nullptr : set_layouts.data();
            VkPipelineLayout lo = VK_NULL_HANDLE;
            if (vkCreatePipelineLayout(dev->device, &lci, nullptr, &lo) != VK_SUCCESS || lo == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<PipelineLayoutState>();
            st->owner_device = dh;
            st->device = dev->device;
            st->layout = lo;
            st->ranges = std::move(ranges);
            const u64 h = pipeline_layouts.insert(std::move(st));
            if (!h) { vkDestroyPipelineLayout(dev->device, lo, nullptr); return -1; }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroyPipelineLayout: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = pipeline_layouts.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            pipeline_layouts.erase(req.handle);
            vkDestroyPipelineLayout(st->device, st->layout, nullptr);
            return 0;
        }
        case Op::CreateGraphicsPipeline: {
            if (in_size < sizeof(CreateGraphicsPipelineReq)) return -1;
            CreateGraphicsPipelineReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto rps = render_passes.get(req.render_pass);
            auto los = pipeline_layouts.get(req.layout);
            auto vsh = shaders.get(req.vert_shader);
            auto fsh = shaders.get(req.frag_shader);
            if ((req.render_pass && !rps) || !los || !vsh || !fsh) return -1;
            if ((rps && rps->owner_device != req.device) || los->owner_device != req.device ||
                vsh->owner_device != req.device || fsh->owner_device != req.device) return -1;
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vsh->module;
            stages[0].pName = "main";
            stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = fsh->module;
            stages[1].pName = "main";
            VkPipelineVertexInputStateCreateInfo vis{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            auto dev = devices.get(req.device);
            if (!dev || req.binding_count > dev->limits.maxVertexInputBindings ||
                req.attribute_count > dev->limits.maxVertexInputAttributes || req.dynamic_mask & ~kGraphicsStates ||
                req.topology > VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) return -1;
            VkVertexInputBindingDescription bindings[kVertexSlots]{};
            VkVertexInputAttributeDescription attrs[kVertexSlots]{};
            u32 bound = 0, used = 0;
            for (u32 i = 0; i < req.binding_count; ++i) {
                const auto& b = req.bindings[i];
                if (b.binding >= kVertexSlots || b.stride > dev->limits.maxVertexInputBindingStride ||
                    b.rate > 1 || (bound & (1u << b.binding))) return -1;
                bound |= 1u << b.binding;
                bindings[i] = {b.binding, b.stride, VkVertexInputRate(b.rate)};
            }
            for (u32 i = 0; i < req.attribute_count; ++i) {
                const auto& a = req.attributes[i];
                if (a.location >= kVertexSlots || a.binding >= kVertexSlots || !(bound & (1u << a.binding)) ||
                    (used & (1u << a.location)) || a.offset > dev->limits.maxVertexInputAttributeOffset ||
                    !a.format || a.format > VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) return -1;
                VkFormatProperties props{};
                vkGetPhysicalDeviceFormatProperties(dev->gpu, VkFormat(a.format), &props);
                if (!(props.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)) return -1;
                used |= 1u << a.location;
                attrs[i] = {a.location, a.binding, VkFormat(a.format), a.offset};
            }
            vis.vertexBindingDescriptionCount = req.binding_count;
            vis.pVertexBindingDescriptions = bindings;
            vis.vertexAttributeDescriptionCount = req.attribute_count;
            vis.pVertexAttributeDescriptions = attrs;
            VkPipelineInputAssemblyStateCreateInfo ias{};
            ias.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
            ias.topology = static_cast<VkPrimitiveTopology>(req.topology);
            VkViewport vp{req.viewport[0], req.viewport[1], req.viewport[2], req.viewport[3], req.viewport[4], req.viewport[5]};
            VkRect2D sc{{req.scissor_x, req.scissor_y}, {req.scissor_width, req.scissor_height}};
            VkPipelineViewportStateCreateInfo vps{};
            vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
            vps.viewportCount = 1;
            vps.pViewports = &vp;
            vps.scissorCount = 1;
            vps.pScissors = &sc;
            VkPipelineRasterizationStateCreateInfo rs{};
            rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = req.cull_mode;
            rs.frontFace = static_cast<VkFrontFace>(req.front_face);
            rs.lineWidth = req.line_width;
            VkPipelineMultisampleStateCreateInfo ms{};
            ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
            const auto& f = req.formats;
            if (!f.samples || f.samples > 64 || (f.samples & (f.samples - 1)) || f.count > dev->limits.maxColorAttachments ||
                (rps && (f.count != 1 || f.samples != 1 || f.depth || f.stencil)) ||
                (!rps && !(dev->enabled & kRendering))) return -1;
            ms.rasterizationSamples = VkSampleCountFlagBits(f.samples);
            VkFormat formats[kColors]{};
            VkPipelineColorBlendAttachmentState cba[kColors]{};
            VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = f.count;
            cb.pAttachments = cba;
            VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                nullptr, 0, f.count, formats, VkFormat(f.depth), VkFormat(f.stencil)};
            VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            if (!pipeline_attachments(*dev, req, formats, cba, ds)) return -1;
            VkGraphicsPipelineCreateInfo pci{};
            pci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            std::memcpy(cb.blendConstants, req.constants, sizeof(req.constants));
            VkDynamicState states[9]{};
            VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            for (u32 i = 0; i <= 8; ++i)
                if (req.dynamic_mask & (1u << i)) states[dyn.dynamicStateCount++] = VkDynamicState(i);
            dyn.pDynamicStates = states;
            pci.pDynamicState = req.dynamic_mask ? &dyn : nullptr;
            pci.stageCount = 2;
            pci.pStages = stages;
            pci.pVertexInputState = &vis;
            pci.pInputAssemblyState = &ias;
            pci.pViewportState = &vps;
            pci.pRasterizationState = &rs;
            pci.pMultisampleState = &ms;
            pci.pColorBlendState = &cb;
            pci.layout = los->layout;
            if (rps) pci.renderPass = rps->rp;
            else pci.pNext = &rendering;
            if (f.depth || f.stencil) pci.pDepthStencilState = &ds;
            VkPipeline pl = VK_NULL_HANDLE;
            if (vkCreateGraphicsPipelines(dev->device, VK_NULL_HANDLE, 1, &pci, nullptr, &pl) != VK_SUCCESS || pl == VK_NULL_HANDLE)
                return -1;
            auto st = std::make_shared<PipelineState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->pipeline = pl;
            st->dynamic = !rps;
            st->formats = f;
            const u64 h = pipelines.insert(std::move(st));
            if (!h) { vkDestroyPipeline(dev->device, pl, nullptr); return -1; }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroyPipeline: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = pipelines.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            pipelines.erase(req.handle);
            vkDestroyPipeline(st->device, st->pipeline, nullptr);
            return 0;
        }
        case Op::AllocateCommandBuffers: {
            if (in_size < sizeof(AllocateCmdBufReq)) return -1;
            AllocateCmdBufReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto ps = command_pools.get(req.command_pool);
            if (!ps || ps->owner_device != req.device) return -1;
            VkCommandBufferAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            ai.commandPool = ps->pool;
            ai.level = static_cast<VkCommandBufferLevel>(req.level);
            ai.commandBufferCount = 1;
            VkCommandBuffer cmd = VK_NULL_HANDLE;
            if (vkAllocateCommandBuffers(ps->device, &ai, &cmd) != VK_SUCCESS || cmd == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<CommandBufferState>();
            st->owner_device = req.device;
            st->device = ps->device;
            st->pool = ps->pool;
            st->pool_handle = req.command_pool;
            st->pool_gen = ps->reset_gen;
            st->cmd = cmd;
            const u64 h = command_buffers.insert(std::move(st));
            if (!h) { vkFreeCommandBuffers(ps->device, ps->pool, 1, &cmd); return -1; }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::FreeCommandBuffers: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = command_buffers.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            command_buffers.erase(req.handle);
            vkFreeCommandBuffers(st->device, st->pool, 1, &st->cmd);
            return 0;
        }
        case Op::BeginCommandBuffer: {
            if (in_size < sizeof(BeginCmdBufReq)) return -1;
            BeginCmdBufReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = command_buffers.get(req.cmd);
            if (!st || st->owner_device != req.device) return -1;
            VkCommandBufferBeginInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            bi.flags = req.flags;
            if (vkBeginCommandBuffer(st->cmd, &bi) != VK_SUCCESS) return -1;
            for (auto& active : st->active_queries) active = {};
            st->active_fb = 0;
            st->active_rp = 0;
            st->dynamic = false;
            st->compute_bound = false;
            st->recording = true;
            st->bound = st->bound_dynamic = false;
            st->pending_layouts.clear();
            if (auto ps = command_pools.get(st->pool_handle)) st->pool_gen = ps->reset_gen;
            return 0;
        }
        case Op::EndCommandBuffer: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = command_buffers.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            if (!st->recording || st->inside()) return -1;
            for (auto active : st->active_queries) if (active.first) return -1;
            st->recording = false;
            return vkEndCommandBuffer(st->cmd) == VK_SUCCESS ? 0 : -1;
        }
        case Op::Transfer: return transfer_command({in, in_size}, out);
        case Op::Compute: return compute_command({in, in_size}, out);
        case Op::CmdDynamicState: {
            if (in_size != sizeof(DynamicReq)) return -1;
            DynamicReq q{};
            std::memcpy(&q, in, sizeof(q));
            auto cs = command_buffers.get(q.cmd);
            if (!cs || cs->owner_device != q.device || !cs->recording) return -1;
            if (q.state != VK_DYNAMIC_STATE_BLEND_CONSTANTS && (!q.faces || (q.faces & ~3u))) return -1;
            switch (q.state) {
            case VK_DYNAMIC_STATE_BLEND_CONSTANTS: vkCmdSetBlendConstants(cs->cmd, q.constants); break;
            case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK: vkCmdSetStencilCompareMask(cs->cmd, q.faces, q.value); break;
            case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK: vkCmdSetStencilWriteMask(cs->cmd, q.faces, q.value); break;
            case VK_DYNAMIC_STATE_STENCIL_REFERENCE: vkCmdSetStencilReference(cs->cmd, q.faces, q.value); break;
            default: return -1;
            }
            return reply(out, VK_SUCCESS);
        }
        case Op::CmdBeginRendering:
        case Op::CmdEndRendering:
            return rendering_command(op, in, in_size, out);
        case Op::CmdBeginRenderPass: {
            if (in_size < sizeof(CmdBeginRenderPassReq)) return -1;
            CmdBeginRenderPassReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            auto rps = render_passes.get(req.render_pass);
            auto fbs = framebuffers.get(req.framebuffer);
            if (!cs || cs->inside() || !rps || !fbs) return -1;
            if (cs->owner_device != req.device || rps->owner_device != req.device || fbs->owner_device != req.device) return -1;
            VkClearValue clear{};
            std::memcpy(clear.color.float32, req.clear_rgba, sizeof(req.clear_rgba));
            VkRenderPassBeginInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            bi.renderPass = rps->rp;
            bi.framebuffer = fbs->fb;
            bi.renderArea = {{req.x, req.y}, {req.width, req.height}};
            bi.clearValueCount = 1;
            bi.pClearValues = &clear;
            vkCmdBeginRenderPass(cs->cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
            cs->active_fb = req.framebuffer;
            cs->active_rp = req.render_pass;
            return 0;
        }
        case Op::CmdEndRenderPass: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.handle);
            if (!cs || cs->owner_device != req.device) return -1;
            if (!cs->active_rp) return -1;
            vkCmdEndRenderPass(cs->cmd);
            if (cs->active_fb && cs->active_rp) {
                auto fbs = framebuffers.get(cs->active_fb);
                auto rps = render_passes.get(cs->active_rp);
                if (fbs && rps && fbs->color_image) {
                    if (auto img = images.get(fbs->color_image); img && img->swapchain_id) {
                        cs->pending_layouts.push_back({fbs->color_image, rps->final_layout});
                    }
                }
            }
            cs->active_fb = 0;
            cs->active_rp = 0;
            return 0;
        }
        case Op::CmdBindPipeline: {
            if (in_size < sizeof(CmdBindPipelineReq)) return -1;
            CmdBindPipelineReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            auto pl = pipelines.get(req.pipeline);
            if (!cs || !pl || cs->owner_device != req.device || pl->owner_device != req.device) return -1;
            if (!cs->recording || req.bind_point != u32(pl->compute)) return -1;
            if (pl->compute) cs->compute_bound = true;
            if (req.bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS) {
                cs->bound = true;
                cs->bound_dynamic = pl->dynamic;
                cs->pipeline_formats = pl->formats;
            }
            vkCmdBindPipeline(cs->cmd, static_cast<VkPipelineBindPoint>(req.bind_point), pl->pipeline);
            return 0;
        }
        case Op::CmdDraw: {
            if (in_size < sizeof(CmdDrawReq)) return -1;
            CmdDrawReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            if (!cs || cs->owner_device != req.device) return -1;
            if (!cs->compatible()) return -1;
            vkCmdDraw(cs->cmd, req.vertex_count, req.instance_count, req.first_vertex, req.first_instance);
            return 0;
        }
        case Op::CmdDrawIndexed: {
            if (in_size < sizeof(CmdDrawIndexedReq)) return -1;
            CmdDrawIndexedReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            if (!cs || cs->owner_device != req.device) return -1;
            if (!cs->compatible()) return -1;
            vkCmdDrawIndexed(cs->cmd, req.index_count, req.instance_count, req.first_index, req.vertex_offset,
                             req.first_instance);
            return 0;
        }
        case Op::CmdDrawIndirect:
        case Op::CmdDrawIndexedIndirect: {
            if (in_size < sizeof(CmdDrawIndirectReq)) return -1;
            CmdDrawIndirectReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            auto cs = command_buffers.get(req.cmd);
            auto buf = buffers.get(req.buffer);
            if (!dev || !cs || !buf || cs->owner_device != req.device || buf->owner_device != req.device) return -1;
            if ((buf->usage & kVkBufferUsageIndirectBufferBit) == 0 || (req.offset & 3u) != 0) return -1;
            if (req.draw_count == 0) {
                return req.offset <= buf->size ? 0 : -1;
            }
            const u64 cmd_size = (op == Op::CmdDrawIndirect) ? 16ull : 20ull;
            if (req.draw_count > 1u) {
                if (!dev->multi_draw_indirect || req.draw_count > dev->max_draw_indirect_count) return -1;
                if (req.stride < cmd_size || (req.stride & 3u) != 0) return -1;
            }
            if (req.offset > buf->size || cmd_size > buf->size - req.offset) return -1;
            if (req.draw_count > 1u) {
                const u64 last_span = static_cast<u64>(req.draw_count - 1u) * static_cast<u64>(req.stride);
                if (last_span > buf->size - req.offset - cmd_size) return -1;
            }
            if (!cs->compatible()) return -1;
            if (op == Op::CmdDrawIndirect) {
                vkCmdDrawIndirect(cs->cmd, buf->buffer, req.offset, req.draw_count, req.stride);
            } else {
                vkCmdDrawIndexedIndirect(cs->cmd, buf->buffer, req.offset, req.draw_count, req.stride);
            }
            return 0;
        }
        case Op::QueueSubmit: {
            if (in_size < sizeof(SubmitCmdReq)) return -1;
            SubmitCmdReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            auto cs = command_buffers.get(req.cmd);
            if (!dev || !cs || cs->owner_device != req.device) return -1;
            VkFence fence = VK_NULL_HANDLE;
            if (req.fence) {
                auto fs = fences.get(req.fence);
                if (!fs || fs->owner_device != req.device) return -1;
                fence = fs->fence;
            }
            VkSemaphore wait_sem = VK_NULL_HANDLE, sig_sem = VK_NULL_HANDLE;
            VkPipelineStageFlags wait_stage = req.wait_stage;
            if (req.wait_semaphore) {
                auto ws = semaphores.get(req.wait_semaphore);
                if (!ws || ws->timeline || ws->owner_device != req.device) return -1;
                wait_sem = ws->semaphore;
            }
            if (req.signal_semaphore) {
                auto ss = semaphores.get(req.signal_semaphore);
                if (!ss || ss->timeline || ss->owner_device != req.device) return -1;
                sig_sem = ss->semaphore;
            }
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.waitSemaphoreCount = wait_sem ? 1 : 0;
            si.pWaitSemaphores = wait_sem ? &wait_sem : nullptr;
            si.pWaitDstStageMask = wait_sem ? &wait_stage : nullptr;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cs->cmd;
            si.signalSemaphoreCount = sig_sem ? 1 : 0;
            si.pSignalSemaphores = sig_sem ? &sig_sem : nullptr;
            if (vkQueueSubmit(dev->queue, 1, &si, fence) != VK_SUCCESS) return -1;
            auto ps = command_pools.get(cs->pool_handle);
            if (ps && cs->pool_gen == ps->reset_gen) {
                for (const auto& op_layout : cs->pending_layouts) {
                    if (auto img = images.get(op_layout.image); img && img->swapchain_id) {
                        if (auto sw = swapchains.get(img->swapchain_id); sw && img->swapchain_index < sw->image_layouts.size()) {
                            sw->image_layouts[img->swapchain_index] = op_layout.layout;
                        }
                    }
                }
            } else {
                cs->pending_layouts.clear();
            }
            return 0;
        }
        case Op::CmdCopyImageToBuffer: {
            if (in_size < sizeof(CmdCopyImageToBufferReq)) return -1;
            CmdCopyImageToBufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            if (!cs || cs->dynamic) return -1;
            auto im = images.get(req.src_image);
            auto buf = buffers.get(req.dst_buffer);
            if (!cs || !im || !buf) return -1;
            if (cs->owner_device != req.device || im->owner_device != req.device || buf->owner_device != req.device) return -1;
            if (!req.width || !req.height || !req.depth) return -1;
            VkBufferImageCopy region{};
            region.bufferOffset = req.buffer_offset;
            region.bufferRowLength = req.row_length;
            region.bufferImageHeight = req.image_height;
            region.imageSubresource = {req.aspect_mask, req.mip_level, req.base_layer, req.layer_count};
            region.imageOffset = {req.x, req.y, req.z};
            region.imageExtent = {req.width, req.height, req.depth};
            vkCmdCopyImageToBuffer(cs->cmd, im->image, static_cast<VkImageLayout>(req.src_layout), buf->buffer, 1, &region);
            return 0;
        }
        case Op::ReadMemory: {
            if (in_size < sizeof(MemoryIoReq)) return -1;
            MemoryIoReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto mst = memories.get(req.memory);
            if (!mst || mst->owner_device != req.device) return -1;
            if (!req.size || req.size > kMaxQueryBytes || req.offset > mst->size || req.size > mst->size - req.offset)
                return -1;
            void* mapped = nullptr;
            if (vkMapMemory(mst->device, mst->memory, req.offset, req.size, 0, &mapped) != VK_SUCCESS || !mapped)
                return -1;
            out.resize(req.size);
            std::memcpy(out.data(), mapped, req.size);
            vkUnmapMemory(mst->device, mst->memory);
            return 0;
        }
        case Op::WriteMemory: {
            if (in_size < sizeof(MemoryIoReq)) return -1;
            MemoryIoReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto mst = memories.get(req.memory);
            if (!mst || mst->owner_device != req.device) return -1;
            if (!req.size || req.size > kMaxQueryBytes || req.offset > mst->size || req.size > mst->size - req.offset)
                return -1;
            if (sizeof(req) + req.size > in_size) return -1;
            void* mapped = nullptr;
            if (vkMapMemory(mst->device, mst->memory, req.offset, req.size, 0, &mapped) != VK_SUCCESS || !mapped)
                return -1;
            std::memcpy(mapped, in + sizeof(req), req.size);
            vkUnmapMemory(mst->device, mst->memory);
            return 0;
        }
        case Op::CmdBindVertexBuffers: {
            if (in_size < sizeof(CmdBindVertexBufferReq)) return -1;
            CmdBindVertexBufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            auto buf = buffers.get(req.buffer);
            if (!cs || !buf || cs->owner_device != req.device || buf->owner_device != req.device) return -1;
            if (req.binding >= kVertexSlots || !(buf->usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) || req.offset >= buf->size)
                return -1;
            const VkDeviceSize off = req.offset;
            vkCmdBindVertexBuffers(cs->cmd, req.binding, 1, &buf->buffer, &off);
            return 0;
        }
        case Op::CmdBindIndexBuffer: {
            if (in_size < sizeof(CmdBindIndexBufferReq)) return -1;
            CmdBindIndexBufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            auto buf = buffers.get(req.buffer);
            if (!cs || !buf || cs->owner_device != req.device || buf->owner_device != req.device) return -1;
            vkCmdBindIndexBuffer(cs->cmd, buf->buffer, req.offset, static_cast<VkIndexType>(req.index_type));
            return 0;
        }
        case Op::CmdCopyBuffer: {
            if (in_size < sizeof(CmdCopyBufferReq)) return -1;
            CmdCopyBufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            if (!cs || cs->dynamic) return -1;
            auto src = buffers.get(req.src_buffer);
            auto dst = buffers.get(req.dst_buffer);
            if (!cs || !src || !dst || cs->owner_device != req.device || src->owner_device != req.device ||
                dst->owner_device != req.device || !req.size) return -1;
            if (req.src_offset > src->size || req.size > src->size - req.src_offset) return -1;
            if (req.dst_offset > dst->size || req.size > dst->size - req.dst_offset) return -1;
            VkBufferCopy copy{req.src_offset, req.dst_offset, req.size};
            vkCmdCopyBuffer(cs->cmd, src->buffer, dst->buffer, 1, &copy);
            return 0;
        }
        case Op::CmdSetViewport: {
            if (in_size < sizeof(CmdSetViewportReq)) return -1;
            CmdSetViewportReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            if (!cs || cs->owner_device != req.device) return -1;
            VkViewport vp{req.x, req.y, req.width, req.height, req.min_depth, req.max_depth};
            vkCmdSetViewport(cs->cmd, 0, 1, &vp);
            return 0;
        }
        case Op::CmdSetScissor: {
            if (in_size < sizeof(CmdSetScissorReq)) return -1;
            CmdSetScissorReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            if (!cs || cs->owner_device != req.device) return -1;
            VkRect2D sc{{req.x, req.y}, {req.width, req.height}};
            vkCmdSetScissor(cs->cmd, 0, 1, &sc);
            return 0;
        }
        case Op::CreateWin32Surface: {
            if (in_size < sizeof(CreateWin32SurfaceReq)) return -1;
            CreateWin32SurfaceReq req{};
            std::memcpy(&req, in, sizeof(req));
            if (!req.instance || !req.hwnd) return -1;
            auto st = std::make_shared<SurfaceState>();
            st->owner_instance = req.instance;
            st->hwnd = req.hwnd;
            const u64 h = surfaces.insert(std::move(st));
            if (!h) return -1;
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroySurface: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = surfaces.get(req.handle);
            if (!st || st->owner_instance != req.device) return -1;
            surfaces.erase(req.handle);
            return 0;
        }
        case Op::CreateSwapchain: {
            if (in_size < sizeof(CreateSwapchainReq)) return -1;
            CreateSwapchainReq req{};
            std::memcpy(&req, in, sizeof(req));
            if (!req.width || !req.height || req.width > 8192 || req.height > 8192 ||
                !req.image_count || req.image_count > kMaxSwapchainImages ||
                !is_supported_swapchain_format(req.format) ||
                (req.present_mode != 0u && req.present_mode != 2u) ||
                req.image_usage == 0u || (req.image_usage & ~kSupportedSwapchainUsage) != 0u ||
                static_cast<u64>(req.width) * req.height * 4ull > kMaxSwapchainFrameBytes)
                return -1;
            auto dev = devices.get(req.device);
            auto surf = surfaces.get(req.surface);
            if (!dev || !surf) return -1;
            if (req.width > dev->max_image_dim_2d || req.height > dev->max_image_dim_2d) return -1;
            const bool fmt_ok = std::any_of(dev->surface_formats.begin(), dev->surface_formats.end(),
                                            [&](const SurfaceFormatPayload& sf) { return sf.format == req.format; });
            if (!fmt_ok) return -1;

            auto sw = std::make_shared<SwapchainState>();
            sw->owner_device = req.device;
            sw->surface = req.surface;
            sw->hwnd = surf->hwnd;
            sw->device = dev->device;
            sw->width = req.width;
            sw->height = req.height;
            sw->format = req.format;
            sw->image_layouts.assign(req.image_count, VK_IMAGE_LAYOUT_UNDEFINED);

            auto cleanup_partial = [&] {
                destroy_swapchain_present(*sw);
                for (u64 ih : sw->image_handles) {
                    if (auto is = images.get(ih)) {
                        images.erase(ih);
                        vkDestroyImage(is->device, is->image, nullptr);
                    }
                }
                for (u64 mh : sw->memory_handles) {
                    if (auto ms = memories.get(mh)) {
                        memories.erase(mh);
                        vkFreeMemory(ms->device, ms->memory, nullptr);
                    }
                }
            };

            if (!init_swapchain_present(*dev, *sw)) return -1;

            for (u32 i = 0; i < req.image_count; ++i) {
                VkImageCreateInfo ici{};
                ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
                ici.imageType = VK_IMAGE_TYPE_2D;
                ici.format = static_cast<VkFormat>(req.format);
                ici.extent = {req.width, req.height, 1};
                ici.mipLevels = 1;
                ici.arrayLayers = 1;
                ici.samples = VK_SAMPLE_COUNT_1_BIT;
                ici.tiling = VK_IMAGE_TILING_OPTIMAL;
                ici.usage = static_cast<VkImageUsageFlags>(req.image_usage) | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
                ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
                ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                VkImage img = VK_NULL_HANDLE;
                if (vkCreateImage(dev->device, &ici, nullptr, &img) != VK_SUCCESS || img == VK_NULL_HANDLE) {
                    cleanup_partial();
                    return -1;
                }
                VkMemoryRequirements mr{};
                vkGetImageMemoryRequirements(dev->device, img, &mr);
                u32 mem_type = ~0u;
                for (u32 t = 0; t < dev->memory.memoryTypeCount; ++t) {
                    if ((mr.memoryTypeBits & (1u << t)) &&
                        (dev->memory.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
                        mem_type = t;
                        break;
                    }
                }
                if (mem_type == ~0u) {
                    for (u32 t = 0; t < dev->memory.memoryTypeCount; ++t) {
                        if (mr.memoryTypeBits & (1u << t)) { mem_type = t; break; }
                    }
                }
                if (mem_type == ~0u) {
                    vkDestroyImage(dev->device, img, nullptr);
                    cleanup_partial();
                    return -1;
                }
                VkMemoryAllocateInfo mai{};
                mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
                mai.allocationSize = mr.size;
                mai.memoryTypeIndex = mem_type;
                VkDeviceMemory mem = VK_NULL_HANDLE;
                if (vkAllocateMemory(dev->device, &mai, nullptr, &mem) != VK_SUCCESS || mem == VK_NULL_HANDLE) {
                    vkDestroyImage(dev->device, img, nullptr);
                    cleanup_partial();
                    return -1;
                }
                if (vkBindImageMemory(dev->device, img, mem, 0) != VK_SUCCESS) {
                    vkDestroyImage(dev->device, img, nullptr);
                    vkFreeMemory(dev->device, mem, nullptr);
                    cleanup_partial();
                    return -1;
                }
                auto ms = std::make_shared<MemoryState>();
                ms->owner_device = req.device;
                ms->device = dev->device;
                ms->memory = mem;
                ms->size = mr.size;
                const u64 mh = memories.insert(std::move(ms));
                if (!mh) {
                    vkDestroyImage(dev->device, img, nullptr);
                    vkFreeMemory(dev->device, mem, nullptr);
                    cleanup_partial();
                    return -1;
                }
                sw->memory_handles.push_back(mh);
                auto is = std::make_shared<ImageState>();
                is->owner_device = req.device;
                is->device = dev->device;
                is->image = img;
                is->width = ici.extent.width;
                is->height = ici.extent.height;
                is->samples = ici.samples;
                is->usage = ici.usage;
                is->swapchain_index = i;
                const u64 ih = images.insert(std::move(is));
                if (!ih) {
                    vkDestroyImage(dev->device, img, nullptr);
                    cleanup_partial();
                    return -1;
                }
                sw->image_handles.push_back(ih);
            }
            const u64 h = swapchains.insert(sw);
            if (!h) {
                cleanup_partial();
                return -1;
            }
            for (u64 ih : sw->image_handles) {
                if (auto is = images.get(ih)) is->swapchain_id = h;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroySwapchain: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto sw = swapchains.get(req.handle);
            if (!sw || sw->owner_device != req.device) return -1;
            swapchains.erase(req.handle);
            // Timeline devices already waited via an empty submit outside the IPC lock.
            auto dev = devices.get(req.device);
            if (!dev || !(dev->enabled & kTimeline)) vkDeviceWaitIdle(sw->device);
            destroy_swapchain_present(*sw);
            for (u64 ih : sw->image_handles) {
                if (auto is = images.get(ih)) {
                    images.erase(ih);
                    vkDestroyImage(is->device, is->image, nullptr);
                }
            }
            for (u64 mh : sw->memory_handles) {
                if (auto ms = memories.get(mh)) {
                    memories.erase(mh);
                    vkFreeMemory(ms->device, ms->memory, nullptr);
                }
            }
            return 0;
        }
        case Op::GetSwapchainImages: {
            if (in_size < sizeof(GetSwapchainImagesReq)) return -1;
            GetSwapchainImagesReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto sw = swapchains.get(req.swapchain);
            if (!sw || sw->owner_device != req.device) return -1;
            const size_t bytes = sw->image_handles.size() * sizeof(u64);
            out.resize(bytes);
            if (bytes) std::memcpy(out.data(), sw->image_handles.data(), bytes);
            return 0;
        }
        case Op::AcquireNextImage: {
            if (in_size < sizeof(AcquireNextImageReq)) return -1;
            AcquireNextImageReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            auto sw = swapchains.get(req.swapchain);
            if (!dev || !sw || sw->owner_device != req.device || sw->image_handles.empty()) return -1;
            // A concurrent acquire must not consume the presenting thread's completion.
            if (sw->present_inflight && vkGetFenceStatus(sw->device, sw->present_fence) != VK_SUCCESS) return -1;
            if (req.semaphore || req.fence) {
                VkSemaphore sem = VK_NULL_HANDLE;
                VkFence fen = VK_NULL_HANDLE;
                if (req.semaphore) {
                    auto ss = semaphores.get(req.semaphore);
                    if (!ss || ss->timeline || ss->owner_device != req.device) return -1;
                    sem = ss->semaphore;
                }
                if (req.fence) {
                    auto fs = fences.get(req.fence);
                    if (!fs || fs->owner_device != req.device) return -1;
                    fen = fs->fence;
                }
                VkSubmitInfo si{};
                si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                si.signalSemaphoreCount = sem ? 1u : 0u;
                si.pSignalSemaphores = sem ? &sem : nullptr;
                if (vkQueueSubmit(dev->queue, 1, &si, fen) != VK_SUCCESS) return -1;
            }
            const u32 count = static_cast<u32>(sw->image_handles.size());
            const u32 idx = sw->next_index % count;
            sw->next_index = (idx + 1u) % count;
            out.resize(sizeof(u32));
            std::memcpy(out.data(), &idx, sizeof(idx));
            return 0;
        }
        case Op::BeginPresent: {
            if (in_size < sizeof(QueuePresentReq)) return -1;
            QueuePresentReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            auto sw = swapchains.get(req.swapchain);
            if (!dev || !sw || sw->owner_device != req.device || req.image_index >= sw->image_handles.size()) return -1;
            VkSemaphore wait_sem = VK_NULL_HANDLE;
            if (req.wait_semaphore) {
                auto ss = semaphores.get(req.wait_semaphore);
                if (!ss || ss->timeline || ss->owner_device != req.device) return -1;
                wait_sem = ss->semaphore;
            }
            auto img = images.get(sw->image_handles[req.image_index]);
            if (!img || !sw->present_cmd || !sw->present_fence || !sw->staging_buf || !sw->staging_ptr || !sw->present_map)
                return -1;
            if (sw->present_inflight) {
                if (vkGetFenceStatus(sw->device, sw->present_fence) != VK_SUCCESS) return -1;
                sw->present_inflight = false;
            }

            if (vkResetCommandBuffer(sw->present_cmd, 0) != VK_SUCCESS) return -1;
            VkCommandBufferBeginInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (vkBeginCommandBuffer(sw->present_cmd, &bi) != VK_SUCCESS) return -1;

            const VkImageLayout old_layout = req.image_index < sw->image_layouts.size()
                                                 ? sw->image_layouts[req.image_index]
                                                 : VK_IMAGE_LAYOUT_UNDEFINED;
            VkPipelineStageFlags src_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
            VkAccessFlags src_access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            if (old_layout == VK_IMAGE_LAYOUT_UNDEFINED) {
                src_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
                src_access = 0;
            } else if (old_layout == VK_IMAGE_LAYOUT_GENERAL) {
                src_stage |= VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
                src_access |= VK_ACCESS_SHADER_WRITE_BIT;
            }
            VkImageMemoryBarrier to_src{};
            to_src.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            to_src.srcAccessMask = src_access;
            to_src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            to_src.oldLayout = old_layout;
            to_src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            to_src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_src.image = img->image;
            to_src.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(sw->present_cmd, src_stage, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                 &to_src);

            VkBufferImageCopy region{};
            region.bufferOffset = 0;
            region.bufferRowLength = 0;
            region.bufferImageHeight = 0;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageOffset = {0, 0, 0};
            region.imageExtent = {sw->width, sw->height, 1};
            vkCmdCopyImageToBuffer(sw->present_cmd, img->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sw->staging_buf, 1,
                                   &region);

            const bool restore_layout =
                old_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL || old_layout == VK_IMAGE_LAYOUT_GENERAL;
            if (restore_layout) {
                VkImageMemoryBarrier back{};
                back.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                back.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
                back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                back.newLayout = old_layout;
                back.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                back.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                back.image = img->image;
                back.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                vkCmdPipelineBarrier(sw->present_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, src_stage, 0, 0, nullptr, 0, nullptr,
                                     1, &back);
            }

            VkBufferMemoryBarrier to_host{};
            to_host.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            to_host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            to_host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            to_host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_host.buffer = sw->staging_buf;
            to_host.offset = 0;
            to_host.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(sw->present_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr,
                                 1, &to_host, 0, nullptr);

            if (vkEndCommandBuffer(sw->present_cmd) != VK_SUCCESS) return -1;
            if (vkResetFences(sw->device, 1, &sw->present_fence) != VK_SUCCESS) return -1;

            VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.waitSemaphoreCount = wait_sem ? 1u : 0u;
            si.pWaitSemaphores = wait_sem ? &wait_sem : nullptr;
            si.pWaitDstStageMask = wait_sem ? &wait_stage : nullptr;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &sw->present_cmd;
            if (vkQueueSubmit(dev->queue, 1, &si, sw->present_fence) != VK_SUCCESS) return -1;
            sw->present_inflight = true;
            if (req.image_index < sw->image_layouts.size()) {
                sw->image_layouts[req.image_index] = restore_layout ? old_layout : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            }

            return 0;
        }
        case Op::QueuePresent: {
            QueuePresentReq req{};
            if (in_size != sizeof(req)) return -1;
            std::memcpy(&req, in, sizeof(req));
            auto sw = swapchains.get(req.swapchain);
            if (!sw || sw->owner_device != req.device || !sw->present_inflight) return -1;
            auto status = vkGetFenceStatus(sw->device, sw->present_fence);
            if (status == VK_NOT_READY) return reply(out, status);
            if (status != VK_SUCCESS) return -1;
            sw->present_inflight = false;
            if (!sw->staging_coherent) {
                VkMappedMemoryRange range{};
                range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
                range.memory = sw->staging_mem;
                range.offset = 0;
                range.size = VK_WHOLE_SIZE;
                if (vkInvalidateMappedMemoryRanges(sw->device, 1, &range) != VK_SUCCESS) return -1;
            }
            std::memcpy(sw->present_map, sw->staging_ptr, static_cast<size_t>(sw->frame_bytes));
            return 0;
        }
        case Op::CreateSampler: {
            if (in_size < sizeof(CreateSamplerReq)) return -1;
            CreateSamplerReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev) return -1;
            VkSamplerCreateInfo sci{};
            sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
            sci.magFilter = static_cast<VkFilter>(req.mag_filter);
            sci.minFilter = static_cast<VkFilter>(req.min_filter);
            sci.mipmapMode = static_cast<VkSamplerMipmapMode>(req.mipmap_mode);
            sci.addressModeU = static_cast<VkSamplerAddressMode>(req.address_mode_u);
            sci.addressModeV = static_cast<VkSamplerAddressMode>(req.address_mode_v);
            sci.addressModeW = static_cast<VkSamplerAddressMode>(req.address_mode_w);
            sci.mipLodBias = req.mip_lod_bias;
            sci.anisotropyEnable = req.anisotropy_enable ? VK_TRUE : VK_FALSE;
            sci.maxAnisotropy = req.max_anisotropy;
            sci.compareEnable = req.compare_enable ? VK_TRUE : VK_FALSE;
            sci.compareOp = static_cast<VkCompareOp>(req.compare_op);
            sci.minLod = req.min_lod;
            sci.maxLod = req.max_lod;
            sci.borderColor = static_cast<VkBorderColor>(req.border_color);
            sci.unnormalizedCoordinates = req.unnormalized_coordinates ? VK_TRUE : VK_FALSE;
            VkSampler smp = VK_NULL_HANDLE;
            if (vkCreateSampler(dev->device, &sci, nullptr, &smp) != VK_SUCCESS || smp == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<SamplerState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->sampler = smp;
            const u64 h = samplers.insert(std::move(st));
            if (!h) { vkDestroySampler(dev->device, smp, nullptr); return -1; }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroySampler: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = samplers.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            samplers.erase(req.handle);
            vkDestroySampler(st->device, st->sampler, nullptr);
            return 0;
        }
        case Op::CreateDescriptorSetLayout: {
            if (in_size < sizeof(CreateDescriptorSetLayoutReq)) return -1;
            CreateDescriptorSetLayoutReq req{};
            std::memcpy(&req, in, sizeof(req));
            if (req.binding_count > kMaxDescriptorSetBindings) return -1;
            auto dev = devices.get(req.device);
            if (!dev) return -1;
            std::vector<VkDescriptorSetLayoutBinding> bindings(req.binding_count);
            for (u32 i = 0; i < req.binding_count; ++i) {
                bindings[i].binding = req.bindings[i].binding;
                bindings[i].descriptorType = static_cast<VkDescriptorType>(req.bindings[i].descriptor_type);
                bindings[i].descriptorCount = req.bindings[i].descriptor_count;
                bindings[i].stageFlags = static_cast<VkShaderStageFlags>(req.bindings[i].stage_flags);
                bindings[i].pImmutableSamplers = nullptr;
            }
            VkDescriptorSetLayoutCreateInfo dci{};
            dci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            dci.flags = req.flags;
            dci.bindingCount = req.binding_count;
            dci.pBindings = bindings.empty() ? nullptr : bindings.data();
            VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
            if (vkCreateDescriptorSetLayout(dev->device, &dci, nullptr, &dsl) != VK_SUCCESS || dsl == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<DescriptorSetLayoutState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->layout = dsl;
            const u64 h = descriptor_set_layouts.insert(std::move(st));
            if (!h) { vkDestroyDescriptorSetLayout(dev->device, dsl, nullptr); return -1; }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroyDescriptorSetLayout: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = descriptor_set_layouts.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            descriptor_set_layouts.erase(req.handle);
            vkDestroyDescriptorSetLayout(st->device, st->layout, nullptr);
            return 0;
        }
        case Op::CreateDescriptorPool: {
            if (in_size < sizeof(CreateDescriptorPoolReq)) return -1;
            CreateDescriptorPoolReq req{};
            std::memcpy(&req, in, sizeof(req));
            if (req.pool_size_count > kMaxDescriptorPoolSizes) return -1;
            auto dev = devices.get(req.device);
            if (!dev) return -1;
            std::vector<VkDescriptorPoolSize> sizes(req.pool_size_count);
            for (u32 i = 0; i < req.pool_size_count; ++i) {
                sizes[i].type = static_cast<VkDescriptorType>(req.pool_sizes[i].type);
                sizes[i].descriptorCount = req.pool_sizes[i].descriptor_count;
            }
            VkDescriptorPoolCreateInfo pci{};
            pci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            pci.flags = req.flags;
            pci.maxSets = req.max_sets;
            pci.poolSizeCount = req.pool_size_count;
            pci.pPoolSizes = sizes.empty() ? nullptr : sizes.data();
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (vkCreateDescriptorPool(dev->device, &pci, nullptr, &pool) != VK_SUCCESS || pool == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<DescriptorPoolState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->pool = pool;
            const u64 h = descriptor_pools.insert(std::move(st));
            if (!h) { vkDestroyDescriptorPool(dev->device, pool, nullptr); return -1; }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroyDescriptorPool: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = descriptor_pools.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            (void)descriptor_sets.take_if([&](const auto& o) {
                return o.owner_device == req.device && o.owner_pool == req.handle;
            });
            descriptor_pools.erase(req.handle);
            vkDestroyDescriptorPool(st->device, st->pool, nullptr);
            return 0;
        }
        case Op::ResetDescriptorPool: {
            if (in_size < sizeof(ResetDescriptorPoolReq)) return -1;
            ResetDescriptorPoolReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = descriptor_pools.get(req.pool);
            if (!st || st->owner_device != req.device) return -1;
            const VkResult res = vkResetDescriptorPool(st->device, st->pool, req.flags);
            if (res != VK_SUCCESS) return -1;
            (void)descriptor_sets.take_if([&](const auto& o) {
                return o.owner_device == req.device && o.owner_pool == req.pool;
            });
            return 0;
        }
        case Op::AllocateDescriptorSet: {
            if (in_size < sizeof(AllocateDescriptorSetReq)) return -1;
            AllocateDescriptorSetReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto ps = descriptor_pools.get(req.pool);
            auto ls = descriptor_set_layouts.get(req.set_layout);
            if (!ps || !ls || ps->owner_device != req.device || ls->owner_device != req.device) return -1;
            VkDescriptorSetAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            ai.descriptorPool = ps->pool;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &ls->layout;
            VkDescriptorSet ds = VK_NULL_HANDLE;
            if (vkAllocateDescriptorSets(ps->device, &ai, &ds) != VK_SUCCESS || ds == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<DescriptorSetState>();
            st->owner_device = req.device;
            st->owner_pool = req.pool;
            st->device = ps->device;
            st->pool = ps->pool;
            st->set = ds;
            const u64 h = descriptor_sets.insert(std::move(st));
            if (!h) {
                (void)vkFreeDescriptorSets(ps->device, ps->pool, 1, &ds);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::FreeDescriptorSet: {
            if (in_size < sizeof(FreeDescriptorSetReq)) return -1;
            FreeDescriptorSetReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = descriptor_sets.get(req.set);
            if (!st || st->owner_device != req.device || st->owner_pool != req.pool) return -1;
            descriptor_sets.erase(req.set);
            return vkFreeDescriptorSets(st->device, st->pool, 1, &st->set) == VK_SUCCESS ? 0 : -1;
        }
        case Op::UpdateDescriptorSet: {
            if (in_size < sizeof(UpdateDescriptorSetReq)) return -1;
            UpdateDescriptorSetReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto ds = descriptor_sets.get(req.dst_set);
            if (!ds || ds->owner_device != req.device) return -1;
            VkWriteDescriptorSet w{};
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = ds->set;
            w.dstBinding = req.dst_binding;
            w.dstArrayElement = req.dst_array_element;
            w.descriptorCount = 1;
            w.descriptorType = static_cast<VkDescriptorType>(req.descriptor_type);
            VkDescriptorBufferInfo bi{};
            VkDescriptorImageInfo ii{};
            if (!req.is_image) {
                if (req.range == 0) return -1;
                auto buf = buffers.get(req.buffer);
                if (!buf || buf->owner_device != req.device) return -1;
                bi.buffer = buf->buffer;
                bi.offset = req.offset;
                bi.range = req.range;
                w.pBufferInfo = &bi;
            } else {
                if (!req.sampler && !req.image_view) return -1;
                VkSampler smp = VK_NULL_HANDLE;
                VkImageView iv = VK_NULL_HANDLE;
                if (req.sampler) {
                    auto ss = samplers.get(req.sampler);
                    if (!ss || ss->owner_device != req.device) return -1;
                    smp = ss->sampler;
                }
                if (req.image_view) {
                    auto vs = image_views.get(req.image_view);
                    if (!vs || vs->owner_device != req.device) return -1;
                    iv = vs->view;
                }
                ii.sampler = smp;
                ii.imageView = iv;
                ii.imageLayout = static_cast<VkImageLayout>(req.image_layout);
                w.pImageInfo = &ii;
            }
            vkUpdateDescriptorSets(ds->device, 1, &w, 0, nullptr);
            return 0;
        }
        case Op::CmdBindDescriptorSets: {
            if (in_size < sizeof(CmdBindDescriptorSetsReq)) return -1;
            CmdBindDescriptorSetsReq req{};
            std::memcpy(&req, in, sizeof(req));
            if (req.set_count > kMaxBoundDescriptorSets) return -1;
            auto cs = command_buffers.get(req.cmd);
            auto lo = pipeline_layouts.get(req.pipeline_layout);
            if (!cs || !lo || cs->owner_device != req.device || lo->owner_device != req.device) return -1;
            std::vector<VkDescriptorSet> sets;
            sets.reserve(req.set_count);
            for (u32 i = 0; i < req.set_count; ++i) {
                auto ds = descriptor_sets.get(req.sets[i]);
                if (!ds || ds->owner_device != req.device) return -1;
                sets.push_back(ds->set);
            }
            vkCmdBindDescriptorSets(cs->cmd, static_cast<VkPipelineBindPoint>(req.pipeline_bind_point),
                                    lo->layout, req.first_set, req.set_count,
                                    sets.empty() ? nullptr : sets.data(), 0, nullptr);
            return 0;
        }
        case Op::CmdCopyBufferToImage: {
            if (in_size < sizeof(CmdCopyBufferToImageReq)) return -1;
            CmdCopyBufferToImageReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            if (!cs || cs->dynamic) return -1;
            auto buf = buffers.get(req.src_buffer);
            auto img = images.get(req.dst_image);
            if (!cs || !buf || !img || cs->owner_device != req.device ||
                buf->owner_device != req.device || img->owner_device != req.device ||
                req.extent_w == 0 || req.extent_h == 0 || req.extent_d == 0 || req.layer_count == 0) return -1;
            VkBufferImageCopy region{};
            region.bufferOffset = req.buffer_offset;
            region.bufferRowLength = req.buffer_row_length;
            region.bufferImageHeight = req.buffer_image_height;
            region.imageSubresource.aspectMask = static_cast<VkImageAspectFlags>(req.aspect_mask);
            region.imageSubresource.mipLevel = req.mip_level;
            region.imageSubresource.baseArrayLayer = req.base_array_layer;
            region.imageSubresource.layerCount = req.layer_count;
            region.imageOffset = {req.offset_x, req.offset_y, req.offset_z};
            region.imageExtent = {req.extent_w, req.extent_h, req.extent_d};
            vkCmdCopyBufferToImage(cs->cmd, buf->buffer, img->image,
                                   static_cast<VkImageLayout>(req.dst_image_layout), 1, &region);
            return 0;
        }
        case Op::CmdImageMemoryBarrier: {
            if (in_size < sizeof(CmdImageMemoryBarrierReq)) return -1;
            CmdImageMemoryBarrierReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            if (!cs || cs->dynamic) return -1;
            auto img = images.get(req.image);
            if (!cs || !img || cs->owner_device != req.device || img->owner_device != req.device ||
                req.level_count == 0 || req.layer_count == 0) return -1;
            VkImageMemoryBarrier barrier{};
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.srcAccessMask = static_cast<VkAccessFlags>(req.src_access_mask);
            barrier.dstAccessMask = static_cast<VkAccessFlags>(req.dst_access_mask);
            VkPipelineStageFlags src_stage = static_cast<VkPipelineStageFlags>(req.src_stage_mask);
            VkPipelineStageFlags dst_stage = static_cast<VkPipelineStageFlags>(req.dst_stage_mask);
            const auto old_raw = static_cast<VkImageLayout>(req.old_layout);
            const auto new_raw = static_cast<VkImageLayout>(req.new_layout);
            barrier.oldLayout = sanitize_layout(old_raw);
            barrier.newLayout = sanitize_layout(new_raw);
            if (old_raw == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
                barrier.srcAccessMask |= VK_ACCESS_TRANSFER_READ_BIT;
                src_stage |= VK_PIPELINE_STAGE_TRANSFER_BIT;
            }
            if (new_raw == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
                barrier.dstAccessMask |= VK_ACCESS_TRANSFER_READ_BIT;
                dst_stage |= VK_PIPELINE_STAGE_TRANSFER_BIT;
            }
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = img->image;
            barrier.subresourceRange.aspectMask = static_cast<VkImageAspectFlags>(req.aspect_mask);
            barrier.subresourceRange.baseMipLevel = req.base_mip_level;
            barrier.subresourceRange.levelCount = req.level_count;
            barrier.subresourceRange.baseArrayLayer = req.base_array_layer;
            barrier.subresourceRange.layerCount = req.layer_count;
            vkCmdPipelineBarrier(cs->cmd, src_stage, dst_stage, 0,
                                 0, nullptr, 0, nullptr, 1, &barrier);
            if (img->swapchain_id) {
                cs->pending_layouts.push_back({req.image, barrier.newLayout});
            }
            return 0;
        }
        default:
            return -1;
        }
    }

    bool on_map_memory(u32, u64 size, u32& out_id, int& out_fd) override {
        if (!size || size > kMaxMemoryMapBytes || (size & 0xFFFull) != 0) return false;
        int fd = static_cast<int>(syscall(SYS_memfd_create, "pntvk-mem", MFD_CLOEXEC));
        if (fd < 0) return false;
        if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
            ::close(fd);
            return false;
        }
        out_id = next_mem_id++;
        out_fd = fd;
        return true;
    }

    bool on_swapchain_buffer(u64 device, u64 swapchain, SwapchainBufferInfo& out_info, int& out_fd) override {
        auto sw = swapchains.get(swapchain);
        if (!sw || sw->owner_device != device || sw->present_fd < 0 || !sw->width || !sw->height) return false;
        int dup_fd = fcntl(sw->present_fd, F_DUPFD_CLOEXEC, 0);
        if (dup_fd < 0) return false;
        out_info.hwnd = sw->hwnd;
        out_info.width = sw->width;
        out_info.height = sw->height;
        out_info.format = sw->format;
        out_info.stride = sw->stride;
        out_info.bytes = static_cast<u32>(sw->frame_bytes);
        out_fd = dup_fd;
        return true;
    }

    bool on_command(const Command& hdr, const u8* payload, u32 size) override {
        if (hdr.op == Op::Ping && size >= sizeof(SerialCmd)) {
            SerialCmd cmd{};
            std::memcpy(&cmd, payload, sizeof(cmd));
            if (header) {
                __atomic_store_n(&header->completed, cmd.serial, __ATOMIC_RELEASE);
                if (__atomic_load_n(&header->waiting, __ATOMIC_ACQUIRE) != 0) wake_all(&header->completed);
            }
            return true;
        }
        return true;
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--probe") == 0) {
        VulkanDaemon daemon;
        return daemon.init(true) ? 0 : 1;
    }
    if (argc > 1 && std::strcmp(argv[1], "--triangle") == 0) {
        VulkanDaemon daemon;
        if (!daemon.init(false) || daemon.physical_handles.empty()) return 1;
        auto first = daemon.physicals.get(daemon.physical_handles[0]);
        return first && run_triangle_test(first->device) ? 0 : 1;
    }

    const size_t map_size = static_cast<size_t>(kHeaderBytes) + kRingSize;
    void* map = mmap(nullptr, map_size, PROT_READ | PROT_WRITE, MAP_SHARED, kRingFd, 0);
    if (map == MAP_FAILED) return 1;

    auto* header = reinterpret_cast<Header*>(map);
    VulkanDaemon daemon;
    daemon.header = header;
    header->version = kProtocolVersion;
    if (!daemon.init(false)) {
        __atomic_store_n(&header->lost, 1u, __ATOMIC_RELEASE);
        wake_all(&header->ready);
        munmap(map, map_size);
        return 1;
    }
    header->api_version = daemon.api_version;
    header->max_physical_devices = static_cast<u32>(daemon.physical_handles.size());
    __atomic_store_n(&header->ready, 1u, __ATOMIC_RELEASE);
    wake_all(&header->ready);

    RingView ring{reinterpret_cast<u8*>(map) + kHeaderBytes, kRingSize, &header->head, &header->tail};
    for (;;) {
        const int cr = serve_control_once(kSocketFd, daemon);
        if (cr < 0) break;
        const DispatchStatus rs = serve_ring_once(*header, ring, daemon, 64);
        if (rs == DispatchStatus::Malformed || rs == DispatchStatus::HandlerError) break;
        if (cr == 0 && rs == DispatchStatus::Empty) {
            pollfd p{kSocketFd, POLLIN, 0};
            (void)poll(&p, 1, 2);
            if (p.revents & (POLLHUP | POLLERR | POLLNVAL)) break;
        }
    }

    for (auto& sw : daemon.swapchains.take_if([](const SwapchainState&) { return true; })) {
        if (sw->device != VK_NULL_HANDLE) vkDeviceWaitIdle(sw->device);
        destroy_swapchain_present(*sw);
    }
    __atomic_store_n(&header->lost, 1u, __ATOMIC_RELEASE);
    wake_all(&header->completed);
    munmap(map, map_size);
    return 0;
}
