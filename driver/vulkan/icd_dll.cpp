// Windows Vulkan ICD (pntvk.dll / pntvk64.dll) for PocketNT.
// Exports the standard Vulkan loader ICD entry points and forwards Phase 1 discovery calls over
// D3DKMTEscape ("PNVK") -> kernel/src/win32k/vulkan.cpp -> Android pntvk daemon.
//
// Clean-room self-contained ABI definitions: no external Vulkan SDK headers required.
#include <windows.h>

#ifndef VKAPI_CALL
#define VKAPI_CALL WINAPI
#endif

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "../common/protocol.hpp"
#include "../common/vk_protocol.hpp"
#include "icd_client.hpp"
#include "vk_features_abi.hpp"
#include "vk_limits_abi.hpp"
#include "modern_wire.hpp"
#include <chrono>

namespace {

// Minimal standard Vulkan C ABI constants & types (Phase 1 discovery surface).
using VkResult = int32_t;
using VkFlags = uint32_t;
using VkBool32 = uint32_t;
using VkDeviceSize = uint64_t;
using VkInstance = void*;
using VkPhysicalDevice = void*;
using PFN_vkVoidFunction = void (*)();

constexpr VkResult VK_SUCCESS = 0;
constexpr VkResult VK_TIMEOUT = 2;
constexpr VkResult VK_INCOMPLETE = 5;
constexpr VkResult VK_ERROR_OUT_OF_HOST_MEMORY = -1;
constexpr VkResult VK_ERROR_INITIALIZATION_FAILED = -3;
constexpr VkResult VK_ERROR_DEVICE_LOST = -4;
constexpr VkResult VK_ERROR_MEMORY_MAP_FAILED = -5;
constexpr VkResult VK_ERROR_LAYER_NOT_PRESENT = -6;
constexpr VkResult VK_ERROR_EXTENSION_NOT_PRESENT = -7;
constexpr VkResult VK_ERROR_FEATURE_NOT_PRESENT = -8;
constexpr VkResult VK_ERROR_INCOMPATIBLE_DRIVER = -9;

constexpr uint32_t VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES = pntvk::abi::kSTypeVulkan11Features;
constexpr uint32_t VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES = pntvk::abi::kSTypeVulkan12Features;
constexpr uint32_t VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES = pntvk::abi::kSTypeVulkan13Features;
constexpr uint32_t VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 = pntvk::abi::kSTypeFeatures2;
constexpr uint32_t VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES =
    pntvk::abi::kSTypeShaderDrawParametersFeatures;
constexpr uint32_t VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT =
    pntvk::abi::kSTypeRobustness2FeaturesExt;

constexpr uint32_t kIcdMagic = 0x01CDC0DEu;
constexpr uint32_t kSupportedIcdVersion = 5;

struct KmtEscape {  // D3DKMT_ESCAPE
    UINT adapter, device, type, flags;
    void* data;
    UINT size, context;
};

using D3DKMTEscapeFn = LONG(WINAPI*)(const KmtEscape*);

namespace wire = pntvk::wire;
using pntvk::u32;
using pntvk::u64;

struct DispatchableObject {
    uintptr_t loader_magic = kIcdMagic;
    u64 enabled = 0;
    bool recording_error = false;
    uint64_t remote_handle = 0;
    uint64_t owner_device = 0;  // owning logical device handle (for command buffers)
    uint32_t queue_family = 0;  // graphics/present queue family chosen at vkCreateDevice
    DispatchableObject* queue = nullptr;  // of a device, once it is asked for
};

struct VkExtensionProperties {
    char extensionName[256];
    uint32_t specVersion;
};

struct VkExtent3D {
    uint32_t width, height, depth;
};

struct VkQueueFamilyProperties {
    VkFlags queueFlags;
    uint32_t queueCount;
    uint32_t timestampValidBits;
    VkExtent3D minImageTransferGranularity;
};

struct VkMemoryType {
    VkFlags propertyFlags;
    uint32_t heapIndex;
};

struct VkMemoryHeap {
    VkDeviceSize size;
    VkFlags flags;
};

struct VkPhysicalDeviceMemoryProperties {
    uint32_t memoryTypeCount;
    VkMemoryType memoryTypes[32];
    uint32_t memoryHeapCount;
    VkMemoryHeap memoryHeaps[16];
};
static_assert(sizeof(VkPhysicalDeviceMemoryProperties) == 520);

struct VkPhysicalDeviceFeatures {
    VkBool32 fields[55];
};
static_assert(sizeof(VkPhysicalDeviceFeatures) == 220);

// Exact Khronos Vulkan 1.0 ABI layout matching guest pointer/size_t width:
// - _WIN64 (ARM64/x64): Limits=504, Properties=824
// - x86-32 (pntvk32):   Limits=496, Properties=816
using VkPhysicalDeviceLimits = pntvk::abi::VkPhysicalDeviceLimitsLayout<size_t>;
using VkPhysicalDeviceProperties = pntvk::abi::VkPhysicalDevicePropertiesLayout<size_t>;
#if defined(_WIN64)
static_assert(sizeof(VkPhysicalDeviceLimits) == 504);
static_assert(sizeof(VkPhysicalDeviceProperties) == 824);
static_assert(offsetof(VkPhysicalDeviceProperties, sparseProperties) == 800);
#else
static_assert(sizeof(VkPhysicalDeviceLimits) == 496);
static_assert(sizeof(VkPhysicalDeviceProperties) == 816);
static_assert(offsetof(VkPhysicalDeviceProperties, sparseProperties) == 792);
#endif
static_assert(alignof(VkPhysicalDeviceLimits) == 8);
static_assert(alignof(VkPhysicalDeviceProperties) == 8);
static_assert(offsetof(VkPhysicalDeviceProperties, deviceName) == 20);
static_assert(offsetof(VkPhysicalDeviceProperties, limits) == 296);

D3DKMTEscapeFn g_escape_fn = nullptr;
SRWLOCK g_lock = SRWLOCK_INIT;
pntvk::IcdClient* g_client = nullptr;
std::vector<DispatchableObject*> g_physicals;
std::mutex g_surfaces_mu;
std::unordered_map<uint64_t, std::pair<uint64_t, uint64_t>> g_surface_hwnds;  // surface -> {instance, hwnd}

pntvk::i32 invoke_escape(pntvk::Escape& e) {
    if (!g_escape_fn) return -1;
    KmtEscape k{gpu::kGpuAdapter, 0, 0, 0, &e, sizeof(e), 0};
    return static_cast<pntvk::i32>(g_escape_fn(&k));
}

pntvk::IcdClient* get_client() {
    AcquireSRWLockExclusive(&g_lock);
    if (!g_client) {
        if (!g_escape_fn) {
            HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
            if (!gdi) gdi = LoadLibraryW(L"gdi32.dll");
            if (gdi) g_escape_fn = reinterpret_cast<D3DKMTEscapeFn>(reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTEscape")));
        }
        if (g_escape_fn) {
            auto* c = new pntvk::IcdClient(invoke_escape);
            if (c->connect()) g_client = c;
            else delete c;
        }
    }
    pntvk::IcdClient* out = g_client;
    ReleaseSRWLockExclusive(&g_lock);
    return out;
}

uint64_t handle_of(VkPhysicalDevice pd) {
    return pd ? reinterpret_cast<DispatchableObject*>(pd)->remote_handle : 0;
}

VkResult VKAPI_CALL pnt_vkEnumerateInstanceVersion(uint32_t* pApiVersion) {
    if (!pApiVersion) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) {
        *pApiVersion = (1u << 22);  // Vulkan 1.0 fallback when daemon is unavailable
        return VK_SUCCESS;
    }
    pntvk::u32 ver = 0;
    if (!c->get_instance_version(ver)) return VK_ERROR_DEVICE_LOST;
    *pApiVersion = ver;
    return VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkEnumerateInstanceExtensionProperties(const char* pLayerName, uint32_t* pCount,
                                                               VkExtensionProperties* pProps) {
    if (pLayerName) return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (!pCount) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) {
        *pCount = 0;
        return VK_SUCCESS;
    }
    std::vector<pntvk::ExtensionPropertyPayload> exts;
    if (!c->enumerate_instance_extensions(exts)) return VK_ERROR_DEVICE_LOST;
    if (!pProps) {
        *pCount = static_cast<uint32_t>(exts.size());
        return VK_SUCCESS;
    }
    const uint32_t copy = std::min<uint32_t>(*pCount, static_cast<uint32_t>(exts.size()));
    for (uint32_t i = 0; i < copy; ++i) {
        std::memset(&pProps[i], 0, sizeof(VkExtensionProperties));
        std::strncpy(pProps[i].extensionName, exts[i].name, sizeof(pProps[i].extensionName) - 1);
        pProps[i].specVersion = exts[i].spec_version;
    }
    *pCount = copy;
    return copy < exts.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

struct VkApplicationInfoAbi {
    uint32_t sType;
    const void* pNext;
    const char* pApplicationName;
    uint32_t applicationVersion;
    const char* pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
};

struct VkInstanceCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    const VkApplicationInfoAbi* pApplicationInfo;
    uint32_t enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
};

VkResult VKAPI_CALL pnt_vkCreateInstance(const VkInstanceCreateInfoAbi* ci, const void*, VkInstance* pInstance) {
    if (!pInstance) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_INITIALIZATION_FAILED;
    if (ci) {
        if (ci->enabledLayerCount) return VK_ERROR_LAYER_NOT_PRESENT;
        if (ci->pApplicationInfo && ci->pApplicationInfo->apiVersion &&
            (ci->pApplicationInfo->apiVersion >> 22) > 1u) {
            return VK_ERROR_INCOMPATIBLE_DRIVER;
        }
        if (ci->enabledExtensionCount) {
            if (!ci->ppEnabledExtensionNames) return VK_ERROR_EXTENSION_NOT_PRESENT;
            std::vector<pntvk::ExtensionPropertyPayload> avail;
            if (!c->enumerate_instance_extensions(avail)) return VK_ERROR_DEVICE_LOST;
            for (uint32_t i = 0; i < ci->enabledExtensionCount; ++i) {
                const char* req = ci->ppEnabledExtensionNames[i];
                if (!req) return VK_ERROR_EXTENSION_NOT_PRESENT;
                bool found = false;
                for (const auto& ep : avail) {
                    if (std::strcmp(ep.name, req) == 0) {
                        found = true;
                        break;
                    }
                }
                if (!found) return VK_ERROR_EXTENSION_NOT_PRESENT;
            }
        }
    }
    auto* inst = new DispatchableObject{};
    inst->remote_handle = 1;
    *pInstance = inst;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyInstance(VkInstance instance, const void*) {
    if (!instance) return;
    auto* inst = reinterpret_cast<DispatchableObject*>(instance);
    {
        std::lock_guard lk(g_surfaces_mu);
        for (auto it = g_surface_hwnds.begin(); it != g_surface_hwnds.end();) {
            if (it->second.first == inst->remote_handle) it = g_surface_hwnds.erase(it);
            else ++it;
        }
    }
    delete inst;
}

VkResult VKAPI_CALL pnt_vkEnumeratePhysicalDevices(VkInstance, uint32_t* pCount, VkPhysicalDevice* pDevices) {
    if (!pCount) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    std::vector<pntvk::u64> handles;
    if (!c->enumerate_physical_devices(handles)) return VK_ERROR_DEVICE_LOST;

    AcquireSRWLockExclusive(&g_lock);
    if (g_physicals.size() < handles.size()) g_physicals.resize(handles.size(), nullptr);
    for (size_t i = 0; i < handles.size(); ++i) {
        if (!g_physicals[i]) g_physicals[i] = new DispatchableObject{};
        g_physicals[i]->remote_handle = handles[i];
    }
    const uint32_t total = static_cast<uint32_t>(handles.size());
    if (!pDevices) {
        *pCount = total;
        ReleaseSRWLockExclusive(&g_lock);
        return VK_SUCCESS;
    }
    const uint32_t copy = std::min<uint32_t>(*pCount, total);
    for (uint32_t i = 0; i < copy; ++i) pDevices[i] = g_physicals[i];
    *pCount = copy;
    ReleaseSRWLockExclusive(&g_lock);
    return copy < total ? VK_INCOMPLETE : VK_SUCCESS;
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceProperties(VkPhysicalDevice pd, VkPhysicalDeviceProperties* pProps) {
    if (!pProps) return;
    std::memset(pProps, 0, sizeof(*pProps));
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    pntvk::PhysicalDevicePropsPayload p{};
    if (!c->get_physical_device_properties(handle_of(pd), p)) return;
    pProps->apiVersion = p.api_version;
    pProps->driverVersion = p.driver_version;
    pProps->vendorID = p.vendor_id;
    pProps->deviceID = p.device_id;
    pProps->deviceType = p.device_type;
    std::strncpy(pProps->deviceName, p.device_name, sizeof(pProps->deviceName) - 1);
    std::memcpy(pProps->pipelineCacheUUID, p.pipeline_cache_uuid, sizeof(pProps->pipelineCacheUUID));
    pntvk::abi::convert_limits_from_wire64(p.limits, pProps->limits);
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceFeatures(VkPhysicalDevice pd, VkPhysicalDeviceFeatures* pFeatures) {
    if (!pFeatures) return;
    std::memset(pFeatures, 0, sizeof(*pFeatures));
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    pntvk::PhysicalDeviceFeaturesPayload p{};
    if (!c->get_physical_device_features(handle_of(pd), p)) return;
    for (uint32_t i = 0; i < 55; ++i) pFeatures->fields[i] = (p.bitmask_lo & (1ull << i)) ? 1u : 0u;
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties* pMem) {
    if (!pMem) return;
    std::memset(pMem, 0, sizeof(*pMem));
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    pntvk::MemoryPropertiesPayload p{};
    if (!c->get_physical_device_memory_properties(handle_of(pd), p)) return;
    pMem->memoryTypeCount = std::min<uint32_t>(p.memory_type_count, 32u);
    pMem->memoryHeapCount = std::min<uint32_t>(p.memory_heap_count, 16u);
    for (uint32_t i = 0; i < pMem->memoryTypeCount; ++i) {
        pMem->memoryTypes[i].propertyFlags = p.memory_types[i].property_flags;
        pMem->memoryTypes[i].heapIndex = p.memory_types[i].heap_index;
    }
    for (uint32_t i = 0; i < pMem->memoryHeapCount; ++i) {
        pMem->memoryHeaps[i].size = p.memory_heaps[i].size;
        pMem->memoryHeaps[i].flags = p.memory_heaps[i].flags;
    }
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice pd, uint32_t* pCount,
                                                             VkQueueFamilyProperties* pProps) {
    if (!pCount) return;
    pntvk::IcdClient* c = get_client();
    if (!c) {
        *pCount = 0;
        return;
    }
    std::vector<pntvk::QueueFamilyPropsPayload> qf;
    if (!c->get_physical_device_queue_families(handle_of(pd), qf)) {
        *pCount = 0;
        return;
    }
    if (!pProps) {
        *pCount = static_cast<uint32_t>(qf.size());
        return;
    }
    const uint32_t copy = std::min<uint32_t>(*pCount, static_cast<uint32_t>(qf.size()));
    for (uint32_t i = 0; i < copy; ++i) {
        pProps[i].queueFlags = qf[i].queue_flags;
        pProps[i].queueCount = qf[i].queue_count;
        pProps[i].timestampValidBits = qf[i].timestamp_valid_bits;
        pProps[i].minImageTransferGranularity = {
            qf[i].min_image_transfer_granularity[0],
            qf[i].min_image_transfer_granularity[1],
            qf[i].min_image_transfer_granularity[2],
        };
    }
    *pCount = copy;
}

using VkBaseInStructureAbi = pntvk::abi::VkBaseInStructureAbi;
using VkPhysicalDeviceFeatures2Abi = pntvk::abi::VkPhysicalDeviceFeatures2Abi;

struct VkDeviceQueueCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t queueFamilyIndex;
    uint32_t queueCount;
    const float* pQueuePriorities;
};

struct VkDeviceCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t queueCreateInfoCount;
    const VkDeviceQueueCreateInfoAbi* pQueueCreateInfos;
    uint32_t enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
    const VkPhysicalDeviceFeatures* pEnabledFeatures;
};

bool any_bool_set(const void* struct_ptr, uint32_t count) {
    const auto* base = reinterpret_cast<const uint8_t*>(struct_ptr);
    const size_t offset = sizeof(VkBaseInStructureAbi);
    const auto* bools = reinterpret_cast<const VkBool32*>(base + offset);
    for (uint32_t i = 0; i < count; ++i) {
        if (bools[i] != 0) return true;
    }
    return false;
}

struct FeatureNode { u64 mask; u32 shift, count; };
FeatureNode feature_node(u32 type) {
    switch (type) {
    case 1000044003: return {pntvk::kRendering, 12, 1};
    case 1000207000: return {pntvk::kTimeline, 37, 1};
    case 1000261000: return {pntvk::kHostReset, 36, 1};
    case 1000211000: return {pntvk::kMemoryModel | pntvk::kMemoryScope | pntvk::kMemoryChains, 41, 3};
    case 1000314007: return {pntvk::kSync2, 9, 1};
    default: return {};
    }
}

VkResult VKAPI_CALL pnt_vkCreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfoAbi* ci, const void*, VkInstance* pDevice) {
    if (!pd || !pDevice) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    pntvk::CreateDeviceReq req{};
    req.physical_device = handle_of(pd);
    req.queue_count = 1;

    if (ci) {
        if (ci->queueCreateInfoCount != 1u || !ci->pQueueCreateInfos || !ci->pQueueCreateInfos[0].pQueuePriorities) {
            return ci->queueCreateInfoCount > 1u ? VK_ERROR_FEATURE_NOT_PRESENT : VK_ERROR_INITIALIZATION_FAILED;
        }
        req.queue_family_index = ci->pQueueCreateInfos[0].queueFamilyIndex;
        req.queue_count = ci->pQueueCreateInfos[0].queueCount;
        if (!req.queue_count) return VK_ERROR_INITIALIZATION_FAILED;
        if (req.queue_count > 1u) return VK_ERROR_FEATURE_NOT_PRESENT;

        if (ci->enabledExtensionCount > pntvk::kMaxRequestedDeviceExtensions ||
            (ci->enabledExtensionCount && !ci->ppEnabledExtensionNames)) {
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        }
        req.ext_count = ci->enabledExtensionCount;
        for (uint32_t i = 0; i < ci->enabledExtensionCount; ++i) {
            const char* name = ci->ppEnabledExtensionNames[i];
            if (!name) return VK_ERROR_EXTENSION_NOT_PRESENT;
            const size_t len = std::strlen(name);
            if (len == 0 || len >= pntvk::kMaxNameBytes) return VK_ERROR_EXTENSION_NOT_PRESENT;
            std::memcpy(req.exts[i], name, len + 1);
        }

        const pntvk::abi::VkPhysicalDeviceFeaturesAbi* feats =
            reinterpret_cast<const pntvk::abi::VkPhysicalDeviceFeaturesAbi*>(ci->pEnabledFeatures);
        u64 seen_modern = 0;
        bool saw_vk11 = false;
        bool saw_sdp = false;
        VkResult pnext_err = VK_SUCCESS;
        const bool walk_ok = pntvk::abi::walk_pnext(
            reinterpret_cast<const VkBaseInStructureAbi*>(ci->pNext),
            [&](const VkBaseInStructureAbi* p) -> bool {
                auto info = feature_node(p->sType);
                if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)
                    info = {pntvk::kSupportedVk12Features, 0, 47};
                if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES)
                    info = {pntvk::kSupportedVk13Features, 0, 15};
                if (info.mask) {
                    if (seen_modern & info.mask) return false;
                    seen_modern |= info.mask;
                    const auto* fields = reinterpret_cast<const u32*>(p + 1);
                    for (u32 i = 0; i < info.count; ++i) {
                        if (!fields[i]) continue;
                        const u64 bit = 1ull << (i + info.shift);
                        if (!(info.mask & bit)) {
                            pnext_err = VK_ERROR_FEATURE_NOT_PRESENT;
                            return false;
                        }
                        req.enabled_ext_flags |= bit;
                    }
                    return true;
                }
                switch (p->sType) {
                case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2:
                    if (feats) {
                        pnext_err = VK_ERROR_INITIALIZATION_FAILED;
                        return false;
                    }
                    feats = &reinterpret_cast<const VkPhysicalDeviceFeatures2Abi*>(p)->features;
                    break;
                case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES: {
                    if (saw_sdp || saw_vk11) {
                        pnext_err = VK_ERROR_INITIALIZATION_FAILED;
                        return false;
                    }
                    saw_vk11 = true;
                    const auto* vk11 = reinterpret_cast<const pntvk::abi::VkPhysicalDeviceVulkan11FeaturesAbi*>(p);
                    for (uint32_t i = 0; i < 12u; ++i) {
                        if (vk11->fields[i] == 0) continue;
                        if (i == 11u) {
                            req.enabled_ext_flags |= pntvk::kExtFeatShaderDrawParameters;
                        } else {
                            pnext_err = VK_ERROR_FEATURE_NOT_PRESENT;
                            return false;
                        }
                    }
                    break;
                }
                case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES: {
                    if (saw_vk11 || saw_sdp) {
                        pnext_err = VK_ERROR_INITIALIZATION_FAILED;
                        return false;
                    }
                    saw_sdp = true;
                    const auto* sdp =
                        reinterpret_cast<const pntvk::abi::VkPhysicalDeviceShaderDrawParametersFeaturesAbi*>(p);
                    if (sdp->shaderDrawParameters != 0) {
                        req.enabled_ext_flags |= pntvk::kExtFeatShaderDrawParameters;
                    }
                    break;
                }
                case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT:
                    if (any_bool_set(p, 3u)) {
                        pnext_err = VK_ERROR_FEATURE_NOT_PRESENT;
                        return false;
                    }
                    break;
                default:
                    // Per Vulkan specification, ignore unrecognized pNext structures untouched.
                    break;
                }
                return true;
            });
        if (!walk_ok) {
            return pnext_err != VK_SUCCESS ? pnext_err : VK_ERROR_INITIALIZATION_FAILED;
        }
        if (feats) {
            req.has_features = 1;
            for (uint32_t i = 0; i < 55u; ++i) {
                if (feats->fields[i]) req.enabled_features_lo |= (1ull << i);
            }
        }
    } else {
        std::vector<pntvk::QueueFamilyPropsPayload> qf;
        if (c->get_physical_device_queue_families(req.physical_device, qf)) {
            for (uint32_t i = 0; i < qf.size(); ++i) {
                if (qf[i].queue_flags & 0x1u) {  // VK_QUEUE_GRAPHICS_BIT
                    req.queue_family_index = i;
                    break;
                }
            }
        }
    }

    pntvk::CreateDeviceReply rep{};
    if (!c->create_device(req, rep)) return VK_ERROR_DEVICE_LOST;
    if (rep.vk_result != VK_SUCCESS || !rep.device) {
        return rep.vk_result != VK_SUCCESS ? rep.vk_result : VK_ERROR_INITIALIZATION_FAILED;
    }
    auto* dev = new DispatchableObject{};
    dev->remote_handle = rep.device;
    dev->queue_family = rep.queue_family_index;
    dev->enabled = req.enabled_ext_flags;
    *pDevice = dev;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyDevice(VkInstance device, const void*) {
    if (!device) return;
    auto* obj = reinterpret_cast<DispatchableObject*>(device);
    if (pntvk::IcdClient* c = get_client()) {
        pntvk::u64 dh = obj->remote_handle;
        (void)c->query(pntvk::Op::DestroyDevice, &dh, sizeof(dh), nullptr, 0, nullptr);
    }
    delete obj->queue;
    delete obj;
}

struct VkShaderModuleCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    size_t codeSize;
    const uint32_t* pCode;
};

struct VkBufferCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    VkDeviceSize size;
    VkFlags usage;
    uint32_t sharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t* pQueueFamilyIndices;
};

struct VkMemoryAllocateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkDeviceSize allocationSize;
    uint32_t memoryTypeIndex;
};

struct VkMemoryRequirementsAbi {
    VkDeviceSize size;
    VkDeviceSize alignment;
    uint32_t memoryTypeBits;
};

VkResult VKAPI_CALL pnt_vkCreateShaderModule(VkInstance device, const VkShaderModuleCreateInfoAbi* pCreateInfo,
                                             const void*, uint64_t* pShaderModule) {
    if (!device || !pCreateInfo || !pShaderModule || !pCreateInfo->pCode) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::u64 handle = 0;
    if (!c->create_shader_module(dev->remote_handle, pCreateInfo->pCode, static_cast<pntvk::u32>(pCreateInfo->codeSize), handle)) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    *pShaderModule = handle;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyShaderModule(VkInstance device, uint64_t shaderModule, const void*) {
    if (!device || !shaderModule) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_shader_module(dev->remote_handle, shaderModule);
    }
}

VkResult VKAPI_CALL pnt_vkCreateBuffer(VkInstance device, const VkBufferCreateInfoAbi* pCreateInfo,
                                       const void*, uint64_t* pBuffer) {
    if (!device || !pCreateInfo || !pBuffer) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::u64 handle = 0;
    if (!c->create_buffer(dev->remote_handle, pCreateInfo->size, pCreateInfo->usage, pCreateInfo->sharingMode, handle)) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    *pBuffer = handle;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyBuffer(VkInstance device, uint64_t buffer, const void*) {
    if (!device || !buffer) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_buffer(dev->remote_handle, buffer);
    }
}

void VKAPI_CALL pnt_vkGetBufferMemoryRequirements(VkInstance device, uint64_t buffer,
                                                  VkMemoryRequirementsAbi* pMemoryRequirements) {
    if (!device || !buffer || !pMemoryRequirements) return;
    std::memset(pMemoryRequirements, 0, sizeof(*pMemoryRequirements));
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::MemoryRequirementsPayload req{};
    if (c->get_buffer_memory_requirements(dev->remote_handle, buffer, req)) {
        pMemoryRequirements->size = req.size;
        pMemoryRequirements->alignment = req.alignment;
        pMemoryRequirements->memoryTypeBits = req.memory_type_bits;
    }
}

VkResult VKAPI_CALL pnt_vkAllocateMemory(VkInstance device, const VkMemoryAllocateInfoAbi* pAllocateInfo,
                                         const void*, uint64_t* pMemory) {
    if (!device || !pAllocateInfo || !pMemory) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::u64 handle = 0;
    if (!c->allocate_memory(dev->remote_handle, pAllocateInfo->allocationSize, pAllocateInfo->memoryTypeIndex, 0, handle)) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    *pMemory = handle;
    return VK_SUCCESS;
}

struct MappedRegion {
    uint64_t device = 0;
    uint64_t offset = 0;
    std::vector<uint8_t> shadow;
};

std::mutex g_maps_mu;
std::unordered_map<uint64_t, MappedRegion> g_maps;

void VKAPI_CALL pnt_vkFreeMemory(VkInstance device, uint64_t memory, const void*) {
    if (!device || !memory) return;
    {
        std::lock_guard lk(g_maps_mu);
        g_maps.erase(memory);
    }
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->free_memory(dev->remote_handle, memory);
    }
}

VkResult VKAPI_CALL pnt_vkBindBufferMemory(VkInstance device, uint64_t buffer, uint64_t memory, VkDeviceSize offset) {
    if (!device || !buffer || !memory) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    return c->bind_buffer_memory(dev->remote_handle, buffer, memory, offset) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

struct VkExtent3DAbi { uint32_t width, height, depth; };
struct VkImageCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t imageType;
    uint32_t format;
    VkExtent3DAbi extent;
    uint32_t mipLevels;
    uint32_t arrayLayers;
    uint32_t samples;
    uint32_t tiling;
    VkFlags usage;
    uint32_t sharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t* pQueueFamilyIndices;
    uint32_t initialLayout;
};

struct VkComponentMappingAbi { uint32_t r, g, b, a; };
struct VkImageSubresourceRangeAbi {
    VkFlags aspectMask;
    uint32_t baseMipLevel;
    uint32_t levelCount;
    uint32_t baseArrayLayer;
    uint32_t layerCount;
};
struct VkImageViewCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint64_t image;
    uint32_t viewType;
    uint32_t format;
    VkComponentMappingAbi components;
    VkImageSubresourceRangeAbi subresourceRange;
};

struct VkFenceCreateInfoAbi { uint32_t sType; const void* pNext; VkFlags flags; };
struct VkCommandPoolCreateInfoAbi { uint32_t sType; const void* pNext; VkFlags flags; uint32_t queueFamilyIndex; };

VkResult VKAPI_CALL pnt_vkCreateImage(VkInstance device, const VkImageCreateInfoAbi* ci, const void*, uint64_t* pImage) {
    if (!device || !ci || !pImage) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::CreateImageReq req{dev->remote_handle, ci->imageType, ci->format, ci->extent.width, ci->extent.height,
                             ci->extent.depth, ci->mipLevels, ci->arrayLayers, ci->samples, ci->tiling, ci->usage,
                             ci->sharingMode, ci->initialLayout};
    pntvk::u64 handle = 0;
    if (!c->create_image(req, handle)) return VK_ERROR_INITIALIZATION_FAILED;
    *pImage = handle;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyImage(VkInstance device, uint64_t image, const void*) {
    if (!device || !image) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_image(dev->remote_handle, image);
    }
}

void VKAPI_CALL pnt_vkGetImageMemoryRequirements(VkInstance device, uint64_t image, VkMemoryRequirementsAbi* mr) {
    if (!device || !image || !mr) return;
    std::memset(mr, 0, sizeof(*mr));
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::MemoryRequirementsPayload req{};
    if (c->get_image_memory_requirements(dev->remote_handle, image, req)) {
        mr->size = req.size;
        mr->alignment = req.alignment;
        mr->memoryTypeBits = req.memory_type_bits;
    }
}

VkResult VKAPI_CALL pnt_vkBindImageMemory(VkInstance device, uint64_t image, uint64_t memory, VkDeviceSize offset) {
    if (!device || !image || !memory) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    return c->bind_image_memory(dev->remote_handle, image, memory, offset) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

VkResult VKAPI_CALL pnt_vkCreateImageView(VkInstance device, const VkImageViewCreateInfoAbi* ci, const void*, uint64_t* pView) {
    if (!device || !ci || !pView) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::CreateImageViewReq req{dev->remote_handle, ci->image, ci->viewType, ci->format,
                                 ci->subresourceRange.aspectMask, ci->subresourceRange.baseMipLevel,
                                 ci->subresourceRange.levelCount, ci->subresourceRange.baseArrayLayer,
                                 ci->subresourceRange.layerCount, 0};
    pntvk::u64 handle = 0;
    if (!c->create_image_view(req, handle)) return VK_ERROR_INITIALIZATION_FAILED;
    *pView = handle;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyImageView(VkInstance device, uint64_t view, const void*) {
    if (!device || !view) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_image_view(dev->remote_handle, view);
    }
}

VkResult VKAPI_CALL pnt_vkCreateFence(VkInstance device, const VkFenceCreateInfoAbi* ci, const void*, uint64_t* pFence) {
    if (!device || !ci || !pFence) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::u64 handle = 0;
    if (!c->create_fence(dev->remote_handle, ci->flags, handle)) return VK_ERROR_INITIALIZATION_FAILED;
    *pFence = handle;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyFence(VkInstance device, uint64_t fence, const void*) {
    if (!device || !fence) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_fence(dev->remote_handle, fence);
    }
}

VkResult VKAPI_CALL pnt_vkGetFenceStatus(VkInstance device, uint64_t fence) {
    if (!device || !fence) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::i32 res = VK_ERROR_DEVICE_LOST;
    return c->get_fence_status(dev->remote_handle, fence, res) ? res : VK_ERROR_DEVICE_LOST;
}

// The daemon answers one question at a time, for all threads, and is given up after 10 seconds. So it never waits long: another
// thread can submit what a fence is waiting for.
VkResult VKAPI_CALL pnt_vkWaitForFences(VkInstance device, uint32_t fenceCount, const uint64_t* pFences,
                                        VkBool32 waitAll, uint64_t timeout) {
    if (!device || !fenceCount || !pFences) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    constexpr uint64_t kSlice = 5'000'000;
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        const uint64_t gone = (GetTickCount64() - start) * 1'000'000;
        uint64_t slice = gone < timeout ? std::min(timeout - gone, kSlice) : 0;
        const bool last = !slice;
        uint32_t signaled = 0;
        for (uint32_t i = 0; i < fenceCount; ++i) {
            pntvk::i32 res = VK_ERROR_DEVICE_LOST;
            if (!c->wait_for_fence(dev->remote_handle, pFences[i], (dev->enabled & pntvk::kTimeline) ? 0 : slice, res)) return VK_ERROR_DEVICE_LOST;
            if (res == VK_SUCCESS) {
                if (!waitAll) return VK_SUCCESS;
                ++signaled;
            } else if (res == VK_TIMEOUT) {
                slice = 0;  // one wait each round
            } else {
                return res;
            }
        }
        if (signaled == fenceCount) return VK_SUCCESS;
        if (last) return VK_TIMEOUT;
        if (dev->enabled & pntvk::kTimeline) Sleep(timeout - gone >= 1000000 ? 1 : 0);
    }
}

VkResult VKAPI_CALL pnt_vkResetFences(VkInstance device, uint32_t fenceCount, const uint64_t* pFences) {
    if (!device || !fenceCount || !pFences) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    for (uint32_t i = 0; i < fenceCount; ++i) {
        if (!c->reset_fence(dev->remote_handle, pFences[i])) return VK_ERROR_INITIALIZATION_FAILED;
    }
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroySemaphore(VkInstance device, uint64_t semaphore, const void*) {
    if (!device || !semaphore) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_semaphore(dev->remote_handle, semaphore);
    }
}

VkResult VKAPI_CALL pnt_vkCreateCommandPool(VkInstance device, const VkCommandPoolCreateInfoAbi* ci, const void*, uint64_t* pPool) {
    if (!device || !ci || !pPool) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::u64 handle = 0;
    if (!c->create_command_pool(dev->remote_handle, ci->queueFamilyIndex, ci->flags, handle)) return VK_ERROR_INITIALIZATION_FAILED;
    *pPool = handle;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyCommandPool(VkInstance device, uint64_t pool, const void*) {
    if (!device || !pool) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_command_pool(dev->remote_handle, pool);
    }
}

VkResult VKAPI_CALL pnt_vkResetCommandPool(VkInstance device, uint64_t pool, VkFlags flags) {
    if (!device || !pool) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    return c->reset_command_pool(dev->remote_handle, pool, flags) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

// A fence on an empty submit covers all prior work on the only queue. Poll it
// outside the kernel lock so another guest thread can signal a pending timeline.
VkResult VKAPI_CALL pnt_vkDeviceWaitIdle(VkInstance device) {
    if (!device) return VK_ERROR_INITIALIZATION_FAILED;
    auto* dev = static_cast<DispatchableObject*>(device);
    auto* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    if (!(dev->enabled & pntvk::kTimeline))
        return c->device_wait_idle(dev->remote_handle) ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
    u64 fence = 0;
    if (!c->create_fence(dev->remote_handle, 0, fence)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    wire::Batch batch{dev->remote_handle, fence, 0, 0};
    wire::Result result{};
    u32 written = 0;
    VkResult rc = VK_ERROR_DEVICE_LOST;
    if (c->query(pntvk::Op::SubmitBatch, &batch, sizeof(batch), &result, sizeof(result), &written) && written == sizeof(result))
        rc = result.result;
    if (!rc) rc = pnt_vkWaitForFences(device, 1, &fence, 1, UINT64_MAX);
    c->destroy_fence(dev->remote_handle, fence);
    return rc;
}

// A device has one queue here, which goes by the device's handle.
void VKAPI_CALL pnt_vkGetDeviceQueue(VkInstance device, uint32_t queueFamilyIndex, uint32_t queueIndex, VkInstance* pQueue) {
    if (!pQueue) return;
    *pQueue = nullptr;
    if (!device) return;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    if (queueFamilyIndex != dev->queue_family || queueIndex != 0u) return;
    static std::mutex mu;
    std::lock_guard lk(mu);
    if (!dev->queue) {
        dev->queue = new DispatchableObject{};
        dev->queue->remote_handle = dev->remote_handle;
        dev->queue->queue_family = dev->queue_family;
        dev->queue->enabled = dev->enabled;
    }
    *pQueue = dev->queue;
}

VkResult VKAPI_CALL pnt_vkQueueWaitIdle(VkInstance queue) {
    return pnt_vkDeviceWaitIdle(queue);
}

struct VkAttachmentDescriptionAbi {
    VkFlags flags;
    uint32_t format;
    uint32_t samples;
    uint32_t loadOp;
    uint32_t storeOp;
    uint32_t stencilLoadOp;
    uint32_t stencilStoreOp;
    uint32_t initialLayout;
    uint32_t finalLayout;
};
struct VkAttachmentReferenceAbi { uint32_t attachment, layout; };
struct VkSubpassDescriptionAbi {
    VkFlags flags;
    uint32_t pipelineBindPoint;
    uint32_t inputAttachmentCount;
    const VkAttachmentReferenceAbi* pInputAttachments;
    uint32_t colorAttachmentCount;
    const VkAttachmentReferenceAbi* pColorAttachments;
    const VkAttachmentReferenceAbi* pResolveAttachments;
    const VkAttachmentReferenceAbi* pDepthStencilAttachment;
    uint32_t preserveAttachmentCount;
    const uint32_t* pPreserveAttachments;
};
struct VkRenderPassCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t attachmentCount;
    const VkAttachmentDescriptionAbi* pAttachments;
    uint32_t subpassCount;
    const VkSubpassDescriptionAbi* pSubpasses;
    uint32_t dependencyCount;
    const void* pDependencies;
};
struct VkPipelineLayoutCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t setLayoutCount;
    const uint64_t* pSetLayouts;
    uint32_t pushConstantRangeCount;
    const void* pPushConstantRanges;
};
struct VkPipelineShaderStageCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t stage;
    uint64_t module;
    const char* pName;
    const void* pSpecializationInfo;
};
struct VkPipelineVertexInputStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t vertexBindingDescriptionCount;
    const void* pVertexBindingDescriptions;
    uint32_t vertexAttributeDescriptionCount;
    const void* pVertexAttributeDescriptions;
};
struct VkPipelineInputAssemblyStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t topology;
    VkBool32 primitiveRestartEnable;
};
struct VkViewportAbi { float x, y, width, height, minDepth, maxDepth; };
struct VkOffset2DAbi { int32_t x, y; };
struct VkExtent2DAbi { uint32_t width, height; };
struct VkRect2DAbi { VkOffset2DAbi offset; VkExtent2DAbi extent; };
struct VkPipelineViewportStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t viewportCount;
    const VkViewportAbi* pViewports;
    uint32_t scissorCount;
    const VkRect2DAbi* pScissors;
};
struct VkPipelineRasterizationStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    VkBool32 depthClampEnable;
    VkBool32 rasterizerDiscardEnable;
    uint32_t polygonMode;
    VkFlags cullMode;
    uint32_t frontFace;
    VkBool32 depthBiasEnable;
    float depthBiasConstantFactor;
    float depthBiasClamp;
    float depthBiasSlopeFactor;
    float lineWidth;
};
struct VkPipelineMultisampleStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t rasterizationSamples;
    VkBool32 sampleShadingEnable;
    float minSampleShading;
    const uint32_t* pSampleMask;
    VkBool32 alphaToCoverageEnable, alphaToOneEnable;
};
struct VkPipelineColorBlendAttachmentStateAbi { VkBool32 blendEnable; uint32_t factors[6]; VkFlags colorWriteMask; };
struct VkPipelineColorBlendStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    VkBool32 logicOpEnable;
    uint32_t logicOp;
    uint32_t attachmentCount;
    const VkPipelineColorBlendAttachmentStateAbi* pAttachments;
    float blendConstants[4];
};
struct PipelineRenderingAbi {
    u32 type;
    const void* next;
    u32 mask, count;
    const u32* colors;
    u32 depth, stencil;
};
struct DepthAbi {
    u32 type;
    const void* next;
    u32 flags, test, write, compare, bounds, stencil;
    pntvk::StencilFace front, back;
    float min_depth, max_depth;
};
static_assert(sizeof(PipelineRenderingAbi) == (sizeof(void*) == 8 ? 40 : 28));
static_assert(sizeof(DepthAbi) == (sizeof(void*) == 8 ? 104 : 96));
struct DynamicAbi {
    u32 type;
    const void* next;
    u32 flags, count;
    const u32* states;
};
struct VkGraphicsPipelineCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t stageCount;
    const VkPipelineShaderStageCreateInfoAbi* pStages;
    const VkPipelineVertexInputStateCreateInfoAbi* pVertexInputState;
    const VkPipelineInputAssemblyStateCreateInfoAbi* pInputAssemblyState;
    const void* pTessellationState;
    const VkPipelineViewportStateCreateInfoAbi* pViewportState;
    const VkPipelineRasterizationStateCreateInfoAbi* pRasterizationState;
    const VkPipelineMultisampleStateCreateInfoAbi* pMultisampleState;
    const void* pDepthStencilState;
    const VkPipelineColorBlendStateCreateInfoAbi* pColorBlendState;
    const DynamicAbi* pDynamicState;
    uint64_t layout;
    uint64_t renderPass;
    uint32_t subpass;
    uint64_t basePipelineHandle;
    int32_t basePipelineIndex;
};
struct VkCommandBufferAllocateInfoAbi { uint32_t sType; const void* pNext; uint64_t commandPool; uint32_t level; uint32_t commandBufferCount; };
struct VkCommandBufferBeginInfoAbi { uint32_t sType; const void* pNext; VkFlags flags; const void* pInheritanceInfo; };
struct VkClearValueAbi { float color[4]; };
struct VkRenderPassBeginInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t renderPass;
    uint64_t framebuffer;
    VkRect2DAbi renderArea;
    uint32_t clearValueCount;
    const VkClearValueAbi* pClearValues;
};
struct VkFramebufferCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint64_t renderPass;
    uint32_t attachmentCount;
    const uint64_t* pAttachments;
    uint32_t width;
    uint32_t height;
    uint32_t layers;
};
struct VkSubmitInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t waitSemaphoreCount;
    const uint64_t* pWaitSemaphores;
    const VkFlags* pWaitDstStageMask;
    uint32_t commandBufferCount;
    VkInstance const* pCommandBuffers;
    uint32_t signalSemaphoreCount;
    const uint64_t* pSignalSemaphores;
};

VkResult VKAPI_CALL pnt_vkCreateRenderPass(VkInstance device, const VkRenderPassCreateInfoAbi* ci, const void*, uint64_t* pRp) {
    if (!device || !ci || !pRp || !ci->pAttachments) return VK_ERROR_INITIALIZATION_FAILED;
    if (ci->attachmentCount != 1 || ci->subpassCount != 1 || ci->dependencyCount != 0 || !ci->pSubpasses) return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkSubpassDescriptionAbi& sub = ci->pSubpasses[0];
    if (ci->pAttachments[0].samples != 1 || sub.pipelineBindPoint != 0 || sub.inputAttachmentCount || sub.colorAttachmentCount != 1 ||
        !sub.pColorAttachments || sub.pColorAttachments[0].attachment != 0 || sub.pResolveAttachments || sub.pDepthStencilAttachment)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    const auto& att = ci->pAttachments[0];
    pntvk::CreateRenderPassReq req{dev->remote_handle, att.format, att.loadOp, att.storeOp, att.initialLayout, att.finalLayout,
                                   sub.pColorAttachments[0].layout};
    pntvk::u64 h = 0;
    if (!c->create_render_pass(req, h)) return VK_ERROR_INITIALIZATION_FAILED;
    *pRp = h;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyRenderPass(VkInstance device, uint64_t rp, const void*) {
    if (!device || !rp) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_render_pass(dev->remote_handle, rp);
    }
}

VkResult VKAPI_CALL pnt_vkCreateFramebuffer(VkInstance device, const VkFramebufferCreateInfoAbi* ci, const void*, uint64_t* pFb) {
    if (!device || !ci || !pFb || !ci->pAttachments) return VK_ERROR_INITIALIZATION_FAILED;
    if (ci->attachmentCount != 1) return VK_ERROR_FEATURE_NOT_PRESENT;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::CreateFramebufferReq req{dev->remote_handle, ci->renderPass, ci->pAttachments[0], ci->width, ci->height, ci->layers, 0};
    pntvk::u64 h = 0;
    if (!c->create_framebuffer(req, h)) return VK_ERROR_INITIALIZATION_FAILED;
    *pFb = h;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyFramebuffer(VkInstance device, uint64_t fb, const void*) {
    if (!device || !fb) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_framebuffer(dev->remote_handle, fb);
    }
}

VkResult VKAPI_CALL pnt_vkCreatePipelineLayout(VkInstance device, const VkPipelineLayoutCreateInfoAbi* ci, const void*, uint64_t* pLayout) {
    if (!device || !ci || !pLayout) return VK_ERROR_INITIALIZATION_FAILED;
    if (ci->setLayoutCount > pntvk::kMaxPipelineDescriptorSetLayouts || ci->pushConstantRangeCount > pntvk::kPushRanges ||
        ci->pNext || ci->flags || (ci->pushConstantRangeCount && !ci->pPushConstantRanges))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (ci->setLayoutCount && !ci->pSetLayouts) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::u64 h = 0;
    if (!ci->setLayoutCount && !ci->pushConstantRangeCount) {
        if (!c->create_pipeline_layout(dev->remote_handle, h)) return VK_ERROR_INITIALIZATION_FAILED;
    } else {
        pntvk::CreatePipelineLayoutReq req{};
        req.device = dev->remote_handle;
        req.set_layout_count = ci->setLayoutCount;
        req.range_count = ci->pushConstantRangeCount;
        if (req.range_count) std::memcpy(req.ranges, ci->pPushConstantRanges, req.range_count * sizeof(req.ranges[0]));
        for (uint32_t i = 0; i < ci->setLayoutCount; ++i) req.set_layouts[i] = ci->pSetLayouts[i];
        if (!c->create_pipeline_layout(req, h)) return VK_ERROR_INITIALIZATION_FAILED;
    }
    *pLayout = h;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyPipelineLayout(VkInstance device, uint64_t layout, const void*) {
    if (!device || !layout) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_pipeline_layout(dev->remote_handle, layout);
    }
}

VkResult VKAPI_CALL pnt_vkCreateGraphicsPipelines(VkInstance device, uint64_t, uint32_t createInfoCount,
                                                  const VkGraphicsPipelineCreateInfoAbi* pCreateInfos,
                                                  const void*, uint64_t* pPipelines) {
    if (!device || !createInfoCount || !pCreateInfos || !pPipelines) return VK_ERROR_INITIALIZATION_FAILED;
    if (createInfoCount != 1) return VK_ERROR_FEATURE_NOT_PRESENT;
    const auto& ci = pCreateInfos[0];
    *pPipelines = 0;
    if (ci.flags || ci.stageCount != 2 || !ci.pStages || !ci.pInputAssemblyState ||
        !ci.pViewportState || !ci.pRasterizationState || !ci.pMultisampleState ||
        ci.pTessellationState || ci.subpass || (!!ci.renderPass == !!ci.pNext))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    pntvk::CreateGraphicsPipelineReq req{};
    auto& formats = req.formats;
    formats.count = 1;
    formats.samples = ci.pMultisampleState->rasterizationSamples;
    if (ci.pNext) {
        const auto* r = static_cast<const PipelineRenderingAbi*>(ci.pNext);
        if (!(static_cast<DispatchableObject*>(device)->enabled & pntvk::kRendering) ||
            r->type != 1000044002 || r->next || r->mask || r->count > pntvk::kColors ||
            (r->count && !r->colors) || (r->depth && r->stencil && r->depth != r->stencil))
            return VK_ERROR_FEATURE_NOT_PRESENT;
        formats.count = r->count;
        if (r->count) std::memcpy(formats.colors, r->colors, sizeof(u32) * r->count);
        formats.depth = r->depth;
        formats.stencil = r->stencil;
        if (r->depth || r->stencil) {
            auto* ds = static_cast<const DepthAbi*>(ci.pDepthStencilState);
            if (!ds || ds->type != 25 || ds->next || ds->flags || ds->bounds ||
                (!r->depth && (ds->test || ds->write)) || (!r->stencil && ds->stencil))
                return VK_ERROR_FEATURE_NOT_PRESENT;
            req.depth = {ds->test, ds->write, ds->compare, ds->stencil, ds->front, ds->back};
        }
    }
    if (auto* d = ci.pDynamicState) {
        if (d->type != 27 || d->next || d->flags || d->count > 6 || (d->count && !d->states))
            return VK_ERROR_FEATURE_NOT_PRESENT;
        for (u32 i = 0; i < d->count; ++i) {
            const auto state = d->states[i];
            if (state > 8 || !(pntvk::kGraphicsStates & (1u << state)) || (req.dynamic_mask & (1u << state))) return VK_ERROR_FEATURE_NOT_PRESENT;
            req.dynamic_mask |= 1u << state;
        }
    }
    if (auto* v = ci.pVertexInputState) {
        req.binding_count = v->vertexBindingDescriptionCount;
        req.attribute_count = v->vertexAttributeDescriptionCount;
        if (v->flags || v->pNext || req.binding_count > pntvk::kVertexSlots || req.attribute_count > pntvk::kVertexSlots ||
            (req.binding_count && !v->pVertexBindingDescriptions) || (req.attribute_count && !v->pVertexAttributeDescriptions))
            return VK_ERROR_FEATURE_NOT_PRESENT;
        if (req.binding_count) std::memcpy(req.bindings, v->pVertexBindingDescriptions, req.binding_count * sizeof(req.bindings[0]));
        if (req.attribute_count) std::memcpy(req.attributes, v->pVertexAttributeDescriptions, req.attribute_count * sizeof(req.attributes[0]));
    }
    const auto& views = *ci.pViewportState;
    const auto& raster = *ci.pRasterizationState;
    const auto& samples = *ci.pMultisampleState;
    if (formats.count && !ci.pColorBlendState) return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkPipelineColorBlendStateCreateInfoAbi empty{};
    const auto& blend = formats.count ? *ci.pColorBlendState : empty;
    if (views.viewportCount != 1 || views.scissorCount != 1 || views.pNext || views.flags ||
        (!(req.dynamic_mask & 1) && !views.pViewports) || (!(req.dynamic_mask & 2) && !views.pScissors) ||
        ci.pInputAssemblyState->primitiveRestartEnable || ci.pInputAssemblyState->pNext || ci.pInputAssemblyState->flags ||
        raster.pNext || raster.flags || raster.depthClampEnable || raster.rasterizerDiscardEnable || raster.polygonMode ||
        raster.depthBiasEnable || (ci.renderPass && formats.samples != 1) || samples.sampleShadingEnable || samples.pSampleMask ||
        samples.pNext || samples.flags || samples.alphaToCoverageEnable || samples.alphaToOneEnable ||
        blend.logicOpEnable || blend.flags || blend.pNext || blend.attachmentCount != formats.count || (formats.count && !blend.pAttachments))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    uint64_t vert = 0, frag = 0;
    for (uint32_t i = 0; i < 2; ++i) {
        if (ci.pStages[i].flags || ci.pStages[i].pNext || !ci.pStages[i].pName || std::strcmp(ci.pStages[i].pName, "main") || ci.pStages[i].pSpecializationInfo) return VK_ERROR_FEATURE_NOT_PRESENT;
        if (ci.pStages[i].stage == 0x01u) vert = ci.pStages[i].module;       // VK_SHADER_STAGE_VERTEX_BIT
        else if (ci.pStages[i].stage == 0x10u) frag = ci.pStages[i].module;  // VK_SHADER_STAGE_FRAGMENT_BIT
    }
    if (!vert || !frag) return VK_ERROR_FEATURE_NOT_PRESENT;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    req.device = dev->remote_handle;
    req.render_pass = ci.renderPass;
    req.layout = ci.layout;
    req.vert_shader = vert;
    req.frag_shader = frag;
    if (!(req.dynamic_mask & 1)) std::memcpy(req.viewport, views.pViewports, sizeof(req.viewport));
    if (!(req.dynamic_mask & 2)) {
        const auto& sc = *views.pScissors;
        req.scissor_x = sc.offset.x;
        req.scissor_y = sc.offset.y;
        req.scissor_width = sc.extent.width;
        req.scissor_height = sc.extent.height;
    }
    req.topology = ci.pInputAssemblyState->topology;
    req.cull_mode = raster.cullMode;
    req.front_face = raster.frontFace;
    req.line_width = raster.lineWidth;
    if (formats.count) std::memcpy(req.blend, blend.pAttachments, formats.count * sizeof(req.blend[0]));
    std::memcpy(req.constants, blend.blendConstants, sizeof(req.constants));
    pntvk::u64 h = 0;
    if (!c->create_graphics_pipeline(req, h)) return VK_ERROR_INITIALIZATION_FAILED;
    pPipelines[0] = h;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyPipeline(VkInstance device, uint64_t pipeline, const void*) {
    if (!device || !pipeline) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_pipeline(dev->remote_handle, pipeline);
    }
}

VkResult VKAPI_CALL pnt_vkAllocateCommandBuffers(VkInstance device, const VkCommandBufferAllocateInfoAbi* ai, VkInstance* pCmds) {
    if (!device || !ai || !pCmds || !ai->commandBufferCount) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    for (uint32_t i = 0; i < ai->commandBufferCount; ++i) {
        pntvk::u64 h = 0;
        if (!c->allocate_command_buffer(dev->remote_handle, ai->commandPool, ai->level, h)) {
            for (uint32_t j = 0; j < i; ++j) {
                auto* obj = reinterpret_cast<DispatchableObject*>(pCmds[j]);
                (void)c->free_command_buffer(dev->remote_handle, obj->remote_handle);
                delete obj;
                pCmds[j] = nullptr;
            }
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        auto* obj = new DispatchableObject{};
        obj->remote_handle = h;
        obj->owner_device = dev->remote_handle;
        obj->enabled = dev->enabled;
        pCmds[i] = obj;
    }
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkFreeCommandBuffers(VkInstance device, uint64_t, uint32_t count, const VkInstance* pCmds) {
    if (!device || !count || !pCmds) return;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::IcdClient* c = get_client();
    for (uint32_t i = 0; i < count; ++i) {
        auto* obj = reinterpret_cast<DispatchableObject*>(pCmds[i]);
        if (!obj) continue;
        if (c) (void)c->free_command_buffer(dev->remote_handle, obj->remote_handle);
        delete obj;
    }
}

VkResult VKAPI_CALL pnt_vkBeginCommandBuffer(VkInstance cmd, const VkCommandBufferBeginInfoAbi* bi) {
    if (!cmd || !bi) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
    obj->recording_error = false;
    return c->begin_command_buffer(obj->owner_device, obj->remote_handle, bi->flags) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

VkResult VKAPI_CALL pnt_vkEndCommandBuffer(VkInstance cmd) {
    if (!cmd) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
    const bool ended = c->end_command_buffer(obj->owner_device, obj->remote_handle);
    return ended && !obj->recording_error ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

void VKAPI_CALL pnt_vkCmdBeginRenderPass(VkInstance cmd, const VkRenderPassBeginInfoAbi* bi, uint32_t) {
    if (!cmd || !bi) return;
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
    pntvk::CmdBeginRenderPassReq req{};
    req.device = obj->owner_device;
    req.cmd = obj->remote_handle;
    req.render_pass = bi->renderPass;
    req.framebuffer = bi->framebuffer;
    req.x = bi->renderArea.offset.x;
    req.y = bi->renderArea.offset.y;
    req.width = bi->renderArea.extent.width;
    req.height = bi->renderArea.extent.height;
    if (bi->clearValueCount && bi->pClearValues) {
        std::memcpy(req.clear_rgba, bi->pClearValues[0].color, sizeof(req.clear_rgba));
    }
    if (!c->cmd_begin_render_pass(req)) obj->recording_error = true;
}

void VKAPI_CALL pnt_vkCmdEndRenderPass(VkInstance cmd) {
    if (!cmd) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
        if (!c->cmd_end_render_pass(obj->owner_device, obj->remote_handle)) obj->recording_error = true;
    }
}

void VKAPI_CALL pnt_vkCmdBindPipeline(VkInstance cmd, uint32_t bindPoint, uint64_t pipeline) {
    if (!cmd || !pipeline) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
        if (!c->cmd_bind_pipeline(obj->owner_device, obj->remote_handle, pipeline, bindPoint)) obj->recording_error = true;
    }
}

void VKAPI_CALL pnt_vkCmdDraw(VkInstance cmd, uint32_t vtxCount, uint32_t instCount, uint32_t firstVtx, uint32_t firstInst) {
    if (!cmd) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
        pntvk::CmdDrawReq req{obj->owner_device, obj->remote_handle, vtxCount, instCount, firstVtx, firstInst};
        if (!c->cmd_draw(req)) obj->recording_error = true;
    }
}

void VKAPI_CALL pnt_vkCmdDrawIndexed(VkInstance cmd, uint32_t idxCount, uint32_t instCount, uint32_t firstIdx,
                                     int32_t vtxOff, uint32_t firstInst) {
    if (!cmd) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
        pntvk::CmdDrawIndexedReq req{obj->owner_device, obj->remote_handle, idxCount, instCount, firstIdx, vtxOff, firstInst, 0};
        if (!c->cmd_draw_indexed(req)) obj->recording_error = true;
    }
}

void VKAPI_CALL pnt_vkCmdDrawIndirect(VkInstance cmd, uint64_t buffer, VkDeviceSize offset, uint32_t drawCount,
                                      uint32_t stride) {
    if (!cmd || !buffer) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
        pntvk::CmdDrawIndirectReq req{obj->owner_device, obj->remote_handle, buffer, offset, drawCount, stride};
        (void)c->cmd_draw_indirect(req);
    }
}

void VKAPI_CALL pnt_vkCmdDrawIndexedIndirect(VkInstance cmd, uint64_t buffer, VkDeviceSize offset, uint32_t drawCount,
                                             uint32_t stride) {
    if (!cmd || !buffer) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
        pntvk::CmdDrawIndirectReq req{obj->owner_device, obj->remote_handle, buffer, offset, drawCount, stride};
        (void)c->cmd_draw_indexed_indirect(req);
    }
}

struct VkImageSubresourceLayersAbi { uint32_t aspectMask, mipLevel, baseArrayLayer, layerCount; };
struct VkOffset3DAbi { int32_t x, y, z; };
struct VkBufferImageCopyAbi {
    VkDeviceSize bufferOffset;
    uint32_t bufferRowLength;
    uint32_t bufferImageHeight;
    VkImageSubresourceLayersAbi imageSubresource;
    VkOffset3DAbi imageOffset;
    VkExtent3DAbi imageExtent;
};

struct VkBufferCopyAbi { VkDeviceSize srcOffset, dstOffset, size; };

void VKAPI_CALL pnt_vkCmdBindVertexBuffers(VkInstance cmd, uint32_t firstBinding, uint32_t bindingCount,
                                           const uint64_t* pBuffers, const VkDeviceSize* pOffsets) {
    if (!cmd) return;
    if (!bindingCount || bindingCount > pntvk::kVertexSlots || firstBinding > pntvk::kVertexSlots - bindingCount ||
        !pBuffers || !pOffsets) {
        static_cast<DispatchableObject*>(cmd)->recording_error = true;
        return;
    }
    if (pntvk::IcdClient* c = get_client()) {
        auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
        for (uint32_t i = 0; i < bindingCount; ++i) {
            pntvk::CmdBindVertexBufferReq req{obj->owner_device, obj->remote_handle, pBuffers[i], pOffsets[i], firstBinding + i, 0};
            if (!c->cmd_bind_vertex_buffer(req)) obj->recording_error = true;
        }
    }
}

void VKAPI_CALL pnt_vkCmdBindIndexBuffer(VkInstance cmd, uint64_t buffer, VkDeviceSize offset, uint32_t indexType) {
    if (!cmd || !buffer) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
        pntvk::CmdBindIndexBufferReq req{obj->owner_device, obj->remote_handle, buffer, offset, indexType, 0};
        (void)c->cmd_bind_index_buffer(req);
    }
}

void VKAPI_CALL pnt_vkCmdCopyBuffer(VkInstance cmd, uint64_t srcBuffer, uint64_t dstBuffer,
                                    uint32_t regionCount, const VkBufferCopyAbi* pRegions) {
    if (!cmd || !srcBuffer || !dstBuffer || !regionCount || !pRegions) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
        for (uint32_t i = 0; i < regionCount; ++i) {
            pntvk::CmdCopyBufferReq req{obj->owner_device, obj->remote_handle, srcBuffer, dstBuffer,
                                        pRegions[i].srcOffset, pRegions[i].dstOffset, pRegions[i].size};
            if (!c->cmd_copy_buffer(req)) obj->recording_error = true;
        }
    }
}

void VKAPI_CALL pnt_vkCmdSetViewport(VkInstance cmd, uint32_t firstViewport, uint32_t viewportCount, const VkViewportAbi* pViewports) {
    if (!cmd || firstViewport != 0 || viewportCount != 1 || !pViewports) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
        const auto& v = pViewports[0];
        pntvk::CmdSetViewportReq req{obj->owner_device, obj->remote_handle, v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth};
        if (!c->cmd_set_viewport(req)) obj->recording_error = true;
    }
}

void VKAPI_CALL pnt_vkCmdSetScissor(VkInstance cmd, uint32_t firstScissor, uint32_t scissorCount, const VkRect2DAbi* pScissors) {
    if (!cmd || firstScissor != 0 || scissorCount != 1 || !pScissors) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
        const auto& s = pScissors[0];
        pntvk::CmdSetScissorReq req{obj->owner_device, obj->remote_handle, s.offset.x, s.offset.y, s.extent.width, s.extent.height};
        if (!c->cmd_set_scissor(req)) obj->recording_error = true;
    }
}

void VKAPI_CALL pnt_vkCmdCopyImageToBuffer(VkInstance cmd, uint64_t srcImage, uint32_t srcImageLayout,
                                           uint64_t dstBuffer, uint32_t regionCount, const VkBufferImageCopyAbi* pRegions) {
    if (!cmd || !srcImage || !dstBuffer || !pRegions) return;
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
    for (uint32_t i = 0; i < regionCount; ++i) {
        const auto& r = pRegions[i];
        pntvk::CmdCopyImageToBufferReq req{obj->owner_device, obj->remote_handle, srcImage, dstBuffer, r.bufferOffset, r.bufferRowLength,
                                           r.bufferImageHeight, srcImageLayout, r.imageSubresource.aspectMask, r.imageSubresource.mipLevel,
                                           r.imageSubresource.baseArrayLayer, r.imageSubresource.layerCount, r.imageOffset.x, r.imageOffset.y,
                                           r.imageOffset.z, r.imageExtent.width, r.imageExtent.height, r.imageExtent.depth, 0};
        if (!c->cmd_copy_image_to_buffer(req)) obj->recording_error = true;
    }
}

VkResult VKAPI_CALL pnt_vkMapMemory(VkInstance device, uint64_t memory, VkDeviceSize offset, VkDeviceSize size,
                                    VkFlags, void** ppData) {
    if (!device || !memory || !ppData || !size || size == ~VkDeviceSize(0)) return VK_ERROR_FEATURE_NOT_PRESENT;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    MappedRegion mr{dev->remote_handle, offset, std::vector<uint8_t>(static_cast<size_t>(size))};
    if (!c->read_memory(dev->remote_handle, memory, offset, mr.shadow.data(), size)) return VK_ERROR_DEVICE_LOST;
    std::lock_guard lk(g_maps_mu);
    auto [it, fresh] = g_maps.try_emplace(memory, std::move(mr));
    if (!fresh) return VK_ERROR_MEMORY_MAP_FAILED;
    *ppData = it->second.shadow.data();
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkUnmapMemory(VkInstance device, uint64_t memory) {
    if (!device || !memory) return;
    MappedRegion mr;
    {
        std::lock_guard lk(g_maps_mu);
        auto it = g_maps.find(memory);
        if (it == g_maps.end()) return;
        mr = std::move(it->second);
        g_maps.erase(it);
    }
    if (pntvk::IcdClient* c = get_client()) {
        (void)c->write_memory(mr.device, memory, mr.offset, mr.shadow.data(), mr.shadow.size());
    }
}

#include "submit_guest.inc"
#include "rendering_guest.inc"
#include "compute_guest.inc"

void VKAPI_CALL pnt_vkCmdPushConstants(void* cmd, u64 layout, u32 stages, u32 offset, u32 size, const void* data) {
    auto* c = static_cast<DispatchableObject*>(cmd);
    if (!c) return;
    pntvk::PushReq req{c->owner_device, c->remote_handle, layout, {stages, offset, size}, 0, {}};
    if (!layout || !data || !req.range.valid()) {
        c->recording_error = true;
        return;
    }
    std::memcpy(req.data, data, size);
    if (single_rpc(pntvk::Op::CmdPushConstants, req) != VK_SUCCESS) c->recording_error = true;
}
#include "query_guest.inc"
#include "dependency_guest.inc"

struct VkWin32SurfaceCreateInfoKHRAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    void* hinstance;
    void* hwnd;
};

struct VkSwapchainCreateInfoKHRAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint64_t surface;
    uint32_t minImageCount;
    uint32_t imageFormat;
    uint32_t imageColorSpace;
    VkExtent2DAbi imageExtent;
    uint32_t imageArrayLayers;
    VkFlags imageUsage;
    uint32_t imageSharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t* pQueueFamilyIndices;
    uint32_t preTransform;
    uint32_t compositeAlpha;
    uint32_t presentMode;
    uint32_t clipped;
    uint64_t oldSwapchain;
};

struct VkPresentInfoKHRAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t waitSemaphoreCount;
    const uint64_t* pWaitSemaphores;
    uint32_t swapchainCount;
    const uint64_t* pSwapchains;
    const uint32_t* pImageIndices;
    VkResult* pResults;
};

struct VkSurfaceCapabilitiesKHRAbi {
    uint32_t minImageCount;
    uint32_t maxImageCount;
    VkExtent2DAbi currentExtent;
    VkExtent2DAbi minImageExtent;
    VkExtent2DAbi maxImageExtent;
    uint32_t maxImageArrayLayers;
    VkFlags supportedTransforms;
    uint32_t currentTransform;
    VkFlags supportedCompositeAlpha;
    VkFlags supportedUsageFlags;
};
static_assert(sizeof(VkSurfaceCapabilitiesKHRAbi) == 52);

struct VkSurfaceFormatKHRAbi {
    uint32_t format;
    uint32_t colorSpace;
};
static_assert(sizeof(VkSurfaceFormatKHRAbi) == 8);

VkResult VKAPI_CALL pnt_vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice pd, uint32_t queueFamilyIndex,
                                                            uint64_t surface, uint32_t* pSupported) {
    if (!pd || !surface || !pSupported) return VK_ERROR_INITIALIZATION_FAILED;
    *pSupported = 0;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    bool sup = false;
    pntvk::SurfaceSupportReq req{handle_of(pd), surface, queueFamilyIndex, 0};
    if (!c->get_physical_device_surface_support(req, sup)) return VK_ERROR_INITIALIZATION_FAILED;
    *pSupported = sup ? 1u : 0u;
    return VK_SUCCESS;
}

VkBool32 VKAPI_CALL pnt_vkGetPhysicalDeviceWin32PresentationSupportKHR(VkPhysicalDevice pd, uint32_t queueFamilyIndex) {
    if (!pd) return 0;
    pntvk::IcdClient* c = get_client();
    if (!c) return 0;
    std::vector<pntvk::QueueFamilyPropsPayload> qf;
    if (!c->get_physical_device_queue_families(handle_of(pd), qf) || queueFamilyIndex >= qf.size()) return 0;
    return (qf[queueFamilyIndex].queue_flags & 0x1u) ? 1u : 0u;  // VK_QUEUE_GRAPHICS_BIT
}

VkResult VKAPI_CALL pnt_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice pd, uint64_t surface,
                                                                 VkSurfaceCapabilitiesKHRAbi* pCaps) {
    if (!pd || !surface || !pCaps) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t max_dim = 4096u;
    uint64_t hwnd = 0;
    {
        std::lock_guard lk(g_surfaces_mu);
        if (auto it = g_surface_hwnds.find(surface); it != g_surface_hwnds.end()) hwnd = it->second.second;
    }
    pntvk::IcdClient* c = get_client();
    if (c) {
        pntvk::PhysicalDevicePropsPayload props{};
        if (c->get_physical_device_properties(handle_of(pd), props) && props.max_image_dimension_2d > 0) {
            max_dim = std::min<uint32_t>(props.max_image_dimension_2d, 8192u);
        }
    }
    const uint32_t cap_dim = std::min<uint32_t>(max_dim, 4096u);
    uint32_t cw = 0, ch = 0;
    const bool have_size = (c && hwnd) ? c->get_surface_size(hwnd, cw, ch) : false;

    pCaps->minImageCount = 2;
    pCaps->maxImageCount = pntvk::kMaxSwapchainImages;
    if (have_size && (cw == 0 || ch == 0)) {
        // Minimized or zero-sized window: report 0x0 per Vulkan Win32 surface rules.
        pCaps->currentExtent = {0, 0};
        pCaps->minImageExtent = {0, 0};
        pCaps->maxImageExtent = {0, 0};
    } else if (have_size) {
        const uint32_t ew = std::min<uint32_t>(cw, max_dim);
        const uint32_t eh = std::min<uint32_t>(ch, max_dim);
        uint32_t max_w = std::max<uint32_t>(cap_dim, ew);
        uint32_t max_h = std::max<uint32_t>(cap_dim, eh);
        if (static_cast<uint64_t>(max_w) * max_h * 4ull > pntvk::kMaxSwapchainFrameBytes) {
            max_w = ew;
            max_h = eh;
        }
        pCaps->currentExtent = {ew, eh};
        pCaps->minImageExtent = {1, 1};
        pCaps->maxImageExtent = {max_w, max_h};
    } else {
        pCaps->currentExtent = {0xFFFFFFFFu, 0xFFFFFFFFu};
        pCaps->minImageExtent = {1, 1};
        pCaps->maxImageExtent = {cap_dim, cap_dim};
    }
    pCaps->maxImageArrayLayers = 1;
    pCaps->supportedTransforms = 1;      // VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
    pCaps->currentTransform = 1;         // VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
    pCaps->supportedCompositeAlpha = 1;  // VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
    pCaps->supportedUsageFlags = pntvk::kSupportedSwapchainUsage;
    return VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkGetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice pd, uint64_t surface,
                                                             uint32_t* pCount, VkSurfaceFormatKHRAbi* pFormats) {
    if (!pd || !surface || !pCount) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    std::vector<pntvk::SurfaceFormatPayload> fmts;
    if (!c->get_physical_device_surface_formats(handle_of(pd), fmts)) return VK_ERROR_DEVICE_LOST;
    if (!pFormats) {
        *pCount = static_cast<uint32_t>(fmts.size());
        return VK_SUCCESS;
    }
    const uint32_t copy = std::min<uint32_t>(*pCount, static_cast<uint32_t>(fmts.size()));
    for (uint32_t i = 0; i < copy; ++i) {
        pFormats[i].format = fmts[i].format;
        pFormats[i].colorSpace = fmts[i].color_space;
    }
    *pCount = copy;
    return copy < fmts.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkGetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice pd, uint64_t surface,
                                                                  uint32_t* pCount, uint32_t* pModes) {
    if (!pd || !surface || !pCount) return VK_ERROR_INITIALIZATION_FAILED;
    static constexpr uint32_t kModes[] = {
        2,  // VK_PRESENT_MODE_FIFO_KHR
        0,  // VK_PRESENT_MODE_IMMEDIATE_KHR
    };
    constexpr uint32_t kTotal = sizeof(kModes) / sizeof(kModes[0]);
    if (!pModes) {
        *pCount = kTotal;
        return VK_SUCCESS;
    }
    const uint32_t copy = std::min<uint32_t>(*pCount, kTotal);
    for (uint32_t i = 0; i < copy; ++i) pModes[i] = kModes[i];
    *pCount = copy;
    return copy < kTotal ? VK_INCOMPLETE : VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkCreateWin32SurfaceKHR(VkInstance instance, const VkWin32SurfaceCreateInfoKHRAbi* ci,
                                                const void*, uint64_t* pSurface) {
    if (!instance || !ci || !pSurface || !ci->hwnd) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* inst = reinterpret_cast<DispatchableObject*>(instance);
    const uint64_t hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ci->hwnd));
    pntvk::u64 h = 0;
    if (!c->create_win32_surface(inst->remote_handle, hwnd, h))
        return VK_ERROR_INITIALIZATION_FAILED;
    {
        std::lock_guard lk(g_surfaces_mu);
        g_surface_hwnds[h] = {inst->remote_handle, hwnd};
    }
    *pSurface = h;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroySurfaceKHR(VkInstance instance, uint64_t surface, const void*) {
    if (!instance || !surface) return;
    {
        std::lock_guard lk(g_surfaces_mu);
        g_surface_hwnds.erase(surface);
    }
    if (pntvk::IcdClient* c = get_client()) {
        auto* inst = reinterpret_cast<DispatchableObject*>(instance);
        (void)c->destroy_surface(inst->remote_handle, surface);
    }
}

VkResult VKAPI_CALL pnt_vkCreateSwapchainKHR(VkInstance device, const VkSwapchainCreateInfoKHRAbi* ci,
                                             const void*, uint64_t* pSwapchain) {
    if (!device || !ci || !pSwapchain || !ci->surface || !ci->imageExtent.width || !ci->imageExtent.height)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (ci->imageArrayLayers != 1u || ci->imageColorSpace != 0u ||
        ci->preTransform != 1u || ci->compositeAlpha != 1u ||
        (ci->presentMode != 0u && ci->presentMode != 2u) ||
        ci->imageUsage == 0u || (ci->imageUsage & ~pntvk::kSupportedSwapchainUsage) != 0u ||
        ci->minImageCount < 2u || ci->minImageCount > pntvk::kMaxSwapchainImages) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (ci->imageSharingMode != 0u) return VK_ERROR_FEATURE_NOT_PRESENT;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::CreateSwapchainReq req{
        dev->remote_handle, ci->surface, ci->imageExtent.width, ci->imageExtent.height,
        ci->imageFormat, ci->minImageCount, ci->presentMode, ci->imageUsage};
    pntvk::u64 h = 0;
    if (!c->create_swapchain(req, h)) return VK_ERROR_INITIALIZATION_FAILED;
    *pSwapchain = h;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroySwapchainKHR(VkInstance device, uint64_t swapchain, const void*) {
    if (!device || !swapchain) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        if ((dev->enabled & pntvk::kTimeline) && pnt_vkDeviceWaitIdle(device) != VK_SUCCESS) return;
        (void)c->destroy_swapchain(dev->remote_handle, swapchain);
    }
}

VkResult VKAPI_CALL pnt_vkGetSwapchainImagesKHR(VkInstance device, uint64_t swapchain, uint32_t* pCount, uint64_t* pImages) {
    if (!device || !swapchain || !pCount) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    std::vector<pntvk::u64> imgs;
    if (!c->get_swapchain_images(dev->remote_handle, swapchain, imgs)) return VK_ERROR_DEVICE_LOST;
    if (!pImages) {
        *pCount = static_cast<uint32_t>(imgs.size());
        return VK_SUCCESS;
    }
    const uint32_t copy = std::min<uint32_t>(*pCount, static_cast<uint32_t>(imgs.size()));
    for (uint32_t i = 0; i < copy; ++i) pImages[i] = imgs[i];
    *pCount = copy;
    return copy < imgs.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkAcquireNextImageKHR(VkInstance device, uint64_t swapchain, uint64_t timeout,
                                              uint64_t semaphore, uint64_t fence, uint32_t* pImageIndex) {
    if (!device || !swapchain || !pImageIndex) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::AcquireNextImageReq req{dev->remote_handle, swapchain, timeout, semaphore, fence};
    pntvk::u32 idx = 0;
    if (!c->acquire_next_image(req, idx)) return VK_ERROR_DEVICE_LOST;
    *pImageIndex = idx;
    return VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkQueuePresentKHR(VkInstance queue, const VkPresentInfoKHRAbi* pi) {
    if (!queue || !pi || !pi->swapchainCount || !pi->pSwapchains || !pi->pImageIndices)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (pi->waitSemaphoreCount && !pi->pWaitSemaphores) {
        if (pi->pResults) {
            for (uint32_t i = 0; i < pi->swapchainCount; ++i) pi->pResults[i] = VK_ERROR_INITIALIZATION_FAILED;
        }
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (pi->waitSemaphoreCount > 1) {
        if (pi->pResults) {
            for (uint32_t i = 0; i < pi->swapchainCount; ++i) pi->pResults[i] = VK_ERROR_FEATURE_NOT_PRESENT;
        }
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* qobj = reinterpret_cast<DispatchableObject*>(queue);
    const uint64_t wait_sem = pi->waitSemaphoreCount ? pi->pWaitSemaphores[0] : 0;
    for (uint32_t i = 0; i < pi->swapchainCount; ++i) {
        pntvk::QueuePresentReq req{qobj->remote_handle, pi->pSwapchains[i], pi->pImageIndices[i], 0, i == 0 ? wait_sem : 0};
        const VkResult r = c->queue_present(req) ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
        if (pi->pResults) pi->pResults[i] = r;
        if (r != VK_SUCCESS) return r;
    }
    return VK_SUCCESS;
}

struct VkSamplerCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t magFilter;
    uint32_t minFilter;
    uint32_t mipmapMode;
    uint32_t addressModeU;
    uint32_t addressModeV;
    uint32_t addressModeW;
    float mipLodBias;
    uint32_t anisotropyEnable;
    float maxAnisotropy;
    uint32_t compareEnable;
    uint32_t compareOp;
    float minLod;
    float maxLod;
    uint32_t borderColor;
    uint32_t unnormalizedCoordinates;
};

struct VkDescriptorSetLayoutBindingAbi {
    uint32_t binding;
    uint32_t descriptorType;
    uint32_t descriptorCount;
    VkFlags stageFlags;
    const uint64_t* pImmutableSamplers;
};

struct VkDescriptorSetLayoutCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t bindingCount;
    const VkDescriptorSetLayoutBindingAbi* pBindings;
};

struct VkDescriptorPoolSizeAbi {
    uint32_t type;
    uint32_t descriptorCount;
};

struct VkDescriptorPoolCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t maxSets;
    uint32_t poolSizeCount;
    const VkDescriptorPoolSizeAbi* pPoolSizes;
};

struct VkDescriptorSetAllocateInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t descriptorPool;
    uint32_t descriptorSetCount;
    const uint64_t* pSetLayouts;
};

struct VkDescriptorImageInfoAbi {
    uint64_t sampler;
    uint64_t imageView;
    uint32_t imageLayout;
};

struct VkDescriptorBufferInfoAbi {
    uint64_t buffer;
    VkDeviceSize offset;
    VkDeviceSize range;
};

struct VkWriteDescriptorSetAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t dstSet;
    uint32_t dstBinding;
    uint32_t dstArrayElement;
    uint32_t descriptorCount;
    uint32_t descriptorType;
    const VkDescriptorImageInfoAbi* pImageInfo;
    const VkDescriptorBufferInfoAbi* pBufferInfo;
    const uint64_t* pTexelBufferView;
};

struct VkImageMemoryBarrierAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags srcAccessMask;
    VkFlags dstAccessMask;
    uint32_t oldLayout;
    uint32_t newLayout;
    uint32_t srcQueueFamilyIndex;
    uint32_t dstQueueFamilyIndex;
    uint64_t image;
    VkImageSubresourceRangeAbi subresourceRange;
};

VkResult VKAPI_CALL pnt_vkCreateSampler(VkInstance device, const VkSamplerCreateInfoAbi* ci, const void*, uint64_t* pSampler) {
    if (!device || !ci || !pSampler) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::CreateSamplerReq req{
        dev->remote_handle, ci->magFilter, ci->minFilter, ci->mipmapMode,
        ci->addressModeU, ci->addressModeV, ci->addressModeW, ci->mipLodBias,
        ci->anisotropyEnable, ci->maxAnisotropy, ci->compareEnable, ci->compareOp,
        ci->minLod, ci->maxLod, ci->borderColor, ci->unnormalizedCoordinates, 0};
    pntvk::u64 h = 0;
    if (!c->create_sampler(req, h)) return VK_ERROR_INITIALIZATION_FAILED;
    *pSampler = h;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroySampler(VkInstance device, uint64_t sampler, const void*) {
    if (!device || !sampler) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_sampler(dev->remote_handle, sampler);
    }
}

VkResult VKAPI_CALL pnt_vkCreateDescriptorSetLayout(VkInstance device, const VkDescriptorSetLayoutCreateInfoAbi* ci,
                                                    const void*, uint64_t* pLayout) {
    if (!device || !ci || !pLayout) return VK_ERROR_INITIALIZATION_FAILED;
    if (ci->bindingCount > pntvk::kMaxDescriptorSetBindings || (ci->bindingCount && !ci->pBindings))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::CreateDescriptorSetLayoutReq req{};
    req.device = dev->remote_handle;
    req.flags = ci->flags;
    req.binding_count = ci->bindingCount;
    for (uint32_t i = 0; i < ci->bindingCount; ++i) {
        if (ci->pBindings[i].pImmutableSamplers) return VK_ERROR_FEATURE_NOT_PRESENT;
        req.bindings[i] = {ci->pBindings[i].binding, ci->pBindings[i].descriptorType,
                           ci->pBindings[i].descriptorCount, ci->pBindings[i].stageFlags};
    }
    pntvk::u64 h = 0;
    if (!c->create_descriptor_set_layout(req, h)) return VK_ERROR_INITIALIZATION_FAILED;
    *pLayout = h;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyDescriptorSetLayout(VkInstance device, uint64_t layout, const void*) {
    if (!device || !layout) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_descriptor_set_layout(dev->remote_handle, layout);
    }
}

VkResult VKAPI_CALL pnt_vkCreateDescriptorPool(VkInstance device, const VkDescriptorPoolCreateInfoAbi* ci,
                                               const void*, uint64_t* pPool) {
    if (!device || !ci || !pPool) return VK_ERROR_INITIALIZATION_FAILED;
    if (ci->poolSizeCount > pntvk::kMaxDescriptorPoolSizes || (ci->poolSizeCount && !ci->pPoolSizes))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::CreateDescriptorPoolReq req{};
    req.device = dev->remote_handle;
    req.flags = ci->flags;
    req.max_sets = ci->maxSets;
    req.pool_size_count = ci->poolSizeCount;
    for (uint32_t i = 0; i < ci->poolSizeCount; ++i)
        req.pool_sizes[i] = {ci->pPoolSizes[i].type, ci->pPoolSizes[i].descriptorCount};
    pntvk::u64 h = 0;
    if (!c->create_descriptor_pool(req, h)) return VK_ERROR_INITIALIZATION_FAILED;
    *pPool = h;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyDescriptorPool(VkInstance device, uint64_t pool, const void*) {
    if (!device || !pool) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_descriptor_pool(dev->remote_handle, pool);
    }
}

VkResult VKAPI_CALL pnt_vkResetDescriptorPool(VkInstance device, uint64_t pool, VkFlags flags) {
    if (!device || !pool) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    return c->reset_descriptor_pool(dev->remote_handle, pool, flags) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

VkResult VKAPI_CALL pnt_vkAllocateDescriptorSets(VkInstance device, const VkDescriptorSetAllocateInfoAbi* ai,
                                                 uint64_t* pDescriptorSets) {
    if (!device || !ai || !pDescriptorSets || !ai->descriptorPool) return VK_ERROR_INITIALIZATION_FAILED;
    if (ai->descriptorSetCount && !ai->pSetLayouts) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    for (uint32_t i = 0; i < ai->descriptorSetCount; ++i) {
        pntvk::u64 h = 0;
        if (!c->allocate_descriptor_set(dev->remote_handle, ai->descriptorPool, ai->pSetLayouts[i], h)) {
            for (uint32_t j = 0; j < i; ++j)
                (void)c->free_descriptor_set(dev->remote_handle, ai->descriptorPool, pDescriptorSets[j]);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        pDescriptorSets[i] = h;
    }
    return VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkFreeDescriptorSets(VkInstance device, uint64_t pool, uint32_t count, const uint64_t* pSets) {
    if (!device || !pool || (count && !pSets)) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    for (uint32_t i = 0; i < count; ++i) {
        if (pSets[i]) (void)c->free_descriptor_set(dev->remote_handle, pool, pSets[i]);
    }
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkUpdateDescriptorSets(VkInstance device, uint32_t writeCount, const VkWriteDescriptorSetAbi* pWrites,
                                           uint32_t, const void*) {
    if (!device || !writeCount || !pWrites) return;
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    for (uint32_t i = 0; i < writeCount; ++i) {
        const auto& w = pWrites[i];
        if (!w.dstSet || !w.descriptorCount) continue;
        for (uint32_t k = 0; k < w.descriptorCount; ++k) {
            pntvk::UpdateDescriptorSetReq req{};
            req.device = dev->remote_handle;
            req.dst_set = w.dstSet;
            req.dst_binding = w.dstBinding;
            req.dst_array_element = w.dstArrayElement + k;
            req.descriptor_type = w.descriptorType;
            if (w.pBufferInfo) {
                req.is_image = 0;
                req.buffer = w.pBufferInfo[k].buffer;
                req.offset = w.pBufferInfo[k].offset;
                req.range = w.pBufferInfo[k].range;
            } else if (w.pImageInfo) {
                req.is_image = 1;
                req.sampler = w.pImageInfo[k].sampler;
                req.image_view = w.pImageInfo[k].imageView;
                req.image_layout = w.pImageInfo[k].imageLayout;
            } else {
                continue;
            }
            (void)c->update_descriptor_set(req);
        }
    }
}

void VKAPI_CALL pnt_vkCmdBindDescriptorSets(VkInstance cmd, uint32_t pipelineBindPoint, uint64_t layout,
                                            uint32_t firstSet, uint32_t descriptorSetCount, const uint64_t* pDescriptorSets,
                                            uint32_t, const uint32_t*) {
    if (!cmd || !layout || descriptorSetCount > pntvk::kMaxBoundDescriptorSets ||
        (descriptorSetCount && !pDescriptorSets))
        return;
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
    pntvk::CmdBindDescriptorSetsReq req{};
    req.device = obj->owner_device;
    req.cmd = obj->remote_handle;
    req.pipeline_layout = layout;
    req.pipeline_bind_point = pipelineBindPoint;
    req.first_set = firstSet;
    req.set_count = descriptorSetCount;
    for (uint32_t i = 0; i < descriptorSetCount; ++i) req.sets[i] = pDescriptorSets[i];
    (void)c->cmd_bind_descriptor_sets(req);
}

void VKAPI_CALL pnt_vkCmdCopyBufferToImage(VkInstance cmd, uint64_t srcBuffer, uint64_t dstImage,
                                           uint32_t dstImageLayout, uint32_t regionCount, const VkBufferImageCopyAbi* pRegions) {
    if (!cmd || !srcBuffer || !dstImage || !regionCount || !pRegions) return;
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
    for (uint32_t i = 0; i < regionCount; ++i) {
        const auto& r = pRegions[i];
        pntvk::CmdCopyBufferToImageReq req{
            obj->owner_device, obj->remote_handle, srcBuffer, dstImage, dstImageLayout,
            r.imageSubresource.aspectMask, r.bufferOffset, r.bufferRowLength, r.bufferImageHeight,
            r.imageSubresource.mipLevel, r.imageSubresource.baseArrayLayer, r.imageSubresource.layerCount,
            r.imageOffset.x, r.imageOffset.y, r.imageOffset.z,
            r.imageExtent.width, r.imageExtent.height, r.imageExtent.depth, 0};
        if (!c->cmd_copy_buffer_to_image(req)) obj->recording_error = true;
    }
}

#include "transfer_guest.inc"

void VKAPI_CALL pnt_vkCmdPipelineBarrier(VkInstance cmd, VkFlags srcStageMask, VkFlags dstStageMask, VkFlags,
                                         uint32_t, const void*, uint32_t, const void*,
                                         uint32_t imageMemoryBarrierCount, const VkImageMemoryBarrierAbi* pImageMemoryBarriers) {
    if (!cmd || !imageMemoryBarrierCount || !pImageMemoryBarriers) return;
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    auto* obj = reinterpret_cast<DispatchableObject*>(cmd);
    for (uint32_t i = 0; i < imageMemoryBarrierCount; ++i) {
        const auto& b = pImageMemoryBarriers[i];
        pntvk::CmdImageMemoryBarrierReq req{
            obj->owner_device, obj->remote_handle, b.image, srcStageMask, dstStageMask,
            b.srcAccessMask, b.dstAccessMask, b.oldLayout, b.newLayout,
            b.subresourceRange.aspectMask, b.subresourceRange.baseMipLevel, b.subresourceRange.levelCount,
            b.subresourceRange.baseArrayLayer, b.subresourceRange.layerCount, 0};
        (void)c->cmd_image_memory_barrier(req);
    }
}

VkResult VKAPI_CALL pnt_vkRunTriangleTest(VkPhysicalDevice physicalDevice, pntvk::TriangleTestPayload* pOut) {
    if (!physicalDevice || !pOut) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* obj = reinterpret_cast<DispatchableObject*>(physicalDevice);
    if (!c->run_triangle_test(obj->remote_handle, *pOut)) return VK_ERROR_DEVICE_LOST;
    return pOut->ok ? VK_SUCCESS : (pOut->vk_result ? pOut->vk_result : VK_ERROR_INITIALIZATION_FAILED);
}

PFN_vkVoidFunction lookup_proc(const char* name);

PFN_vkVoidFunction VKAPI_CALL pnt_vkGetDeviceProcAddr(VkInstance device, const char* pName) {
    if (!device || !pName) return nullptr;
    const auto enabled = static_cast<DispatchableObject*>(device)->enabled;
    const auto matches = [&](const char* core, const char* suffix) {
        const auto n = std::strlen(core);
        return !std::strncmp(pName, core, n) && (!pName[n] || !std::strcmp(pName + n, suffix));
    };
    if (!(enabled & pntvk::kRendering) && (matches("vkCmdBeginRendering", "KHR") ||
        matches("vkCmdEndRendering", "KHR"))) return nullptr;
    if (!(enabled & pntvk::kTimeline) && (matches("vkSignalSemaphore", "KHR") ||
        matches("vkWaitSemaphores", "KHR") || matches("vkGetSemaphoreCounterValue", "KHR"))) return nullptr;
    if (!(enabled & pntvk::kHostReset) && matches("vkResetQueryPool", "EXT")) return nullptr;
    if (!(enabled & pntvk::kSync2) && (matches("vkQueueSubmit2", "KHR") ||
        matches("vkCmdPipelineBarrier2", "KHR") || matches("vkCmdWriteTimestamp2", "KHR") ||
        matches("vkCmdSetEvent2", "KHR") || matches("vkCmdResetEvent2", "KHR") ||
        matches("vkCmdWaitEvents2", "KHR"))) return nullptr;
    return lookup_proc(pName);
}

struct VkFormatPropertiesAbi {
    VkFlags linearTilingFeatures;
    VkFlags optimalTilingFeatures;
    VkFlags bufferFeatures;
};
static_assert(sizeof(VkFormatPropertiesAbi) == 12);

struct VkImageFormatPropertiesAbi {
    VkExtent3D maxExtent;
    uint32_t maxMipLevels;
    uint32_t maxArrayLayers;
    VkFlags sampleCounts;
    VkDeviceSize maxResourceSize;
};
static_assert(sizeof(VkImageFormatPropertiesAbi) == 32);

struct VkFormatProperties2Abi {
    uint32_t sType;
    void* pNext;
    VkFormatPropertiesAbi formatProperties;
};

struct VkPhysicalDeviceImageFormatInfo2Abi {
    uint32_t sType;
    const void* pNext;
    uint32_t format;
    uint32_t type;
    uint32_t tiling;
    VkFlags usage;
    VkFlags flags;
};

struct VkImageFormatProperties2Abi {
    uint32_t sType;
    void* pNext;
    VkImageFormatPropertiesAbi imageFormatProperties;
};

struct VkPhysicalDeviceProperties2Abi {
    uint32_t sType;
    void* pNext;
    VkPhysicalDeviceProperties properties;
};

struct VkPhysicalDeviceMemoryProperties2Abi {
    uint32_t sType;
    void* pNext;
    VkPhysicalDeviceMemoryProperties memoryProperties;
};

struct VkQueueFamilyProperties2Abi {
    uint32_t sType;
    void* pNext;
    VkQueueFamilyProperties queueFamilyProperties;
};

struct VkPhysicalDeviceSurfaceInfo2KHRAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t surface;
};

struct VkSurfaceCapabilities2KHRAbi {
    uint32_t sType;
    void* pNext;
    VkSurfaceCapabilitiesKHRAbi surfaceCapabilities;
};

struct VkSurfaceFormat2KHRAbi {
    uint32_t sType;
    void* pNext;
    VkSurfaceFormatKHRAbi surfaceFormat;
};

#if defined(_WIN64)
static_assert(offsetof(VkPhysicalDeviceProperties2Abi, properties) == 16 &&
              sizeof(VkPhysicalDeviceProperties2Abi) == 840);
static_assert(offsetof(VkPhysicalDeviceMemoryProperties2Abi, memoryProperties) == 16 &&
              sizeof(VkPhysicalDeviceMemoryProperties2Abi) == 536);
static_assert(offsetof(VkImageFormatProperties2Abi, imageFormatProperties) == 16 &&
              sizeof(VkImageFormatProperties2Abi) == 48);
static_assert(offsetof(VkPhysicalDeviceSurfaceInfo2KHRAbi, surface) == 16 &&
              sizeof(VkPhysicalDeviceSurfaceInfo2KHRAbi) == 24);
#else
static_assert(offsetof(VkPhysicalDeviceProperties2Abi, properties) == 8 &&
              sizeof(VkPhysicalDeviceProperties2Abi) == 824);
static_assert(offsetof(VkPhysicalDeviceMemoryProperties2Abi, memoryProperties) == 8 &&
              sizeof(VkPhysicalDeviceMemoryProperties2Abi) == 528);
static_assert(offsetof(VkImageFormatProperties2Abi, imageFormatProperties) == 8 &&
              sizeof(VkImageFormatProperties2Abi) == 40);
static_assert(offsetof(VkPhysicalDeviceSurfaceInfo2KHRAbi, surface) == 8 &&
              sizeof(VkPhysicalDeviceSurfaceInfo2KHRAbi) == 16);
#endif

void VKAPI_CALL pnt_vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice pd, uint32_t format,
                                                      VkFormatPropertiesAbi* pFormatProperties) {
    if (!pFormatProperties) return;
    std::memset(pFormatProperties, 0, sizeof(*pFormatProperties));
    if (!pd) return;
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    pntvk::FormatPropertiesPayload p{};
    if (!c->get_physical_device_format_properties(handle_of(pd), format, p)) return;
    pFormatProperties->linearTilingFeatures = p.linear_tiling_features;
    pFormatProperties->optimalTilingFeatures = p.optimal_tiling_features;
    pFormatProperties->bufferFeatures = p.buffer_features;
}

VkResult VKAPI_CALL pnt_vkGetPhysicalDeviceImageFormatProperties(VkPhysicalDevice pd, uint32_t format, uint32_t type,
                                                                 uint32_t tiling, VkFlags usage, VkFlags flags,
                                                                 VkImageFormatPropertiesAbi* pImageFormatProperties) {
    if (!pd || !pImageFormatProperties) return VK_ERROR_INITIALIZATION_FAILED;
    std::memset(pImageFormatProperties, 0, sizeof(*pImageFormatProperties));
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    pntvk::ImageFormatPropertiesReq req{handle_of(pd), format, type, tiling, usage, flags, 0};
    pntvk::ImageFormatPropertiesPayload p{};
    if (!c->get_physical_device_image_format_properties(req, p)) return VK_ERROR_DEVICE_LOST;
    if (p.vk_result != VK_SUCCESS) return p.vk_result;
    pImageFormatProperties->maxExtent = {p.max_width, p.max_height, p.max_depth};
    pImageFormatProperties->maxMipLevels = p.max_mip_levels;
    pImageFormatProperties->maxArrayLayers = p.max_array_layers;
    pImageFormatProperties->sampleCounts = p.sample_counts;
    pImageFormatProperties->maxResourceSize = p.max_resource_size;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceSparseImageFormatProperties(VkPhysicalDevice, uint32_t, uint32_t, uint32_t,
                                                                   VkFlags, uint32_t, uint32_t* pPropertyCount, void*) {
    if (pPropertyCount) *pPropertyCount = 0;
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceProperties2(VkPhysicalDevice pd, VkPhysicalDeviceProperties2Abi* pProps) {
    if (!pProps) return;
    pnt_vkGetPhysicalDeviceProperties(pd, &pProps->properties);
    if (!pd || !pProps->pNext) return;
    pntvk::PhysicalDeviceFeaturesExtPayload ef{};
    auto* c = get_client();
    if (!c || !c->get_physical_device_features_ext(handle_of(pd), ef)) return;
    pntvk::abi::walk_pnext(static_cast<pntvk::abi::VkBaseOutStructureAbi*>(pProps->pNext), [&](auto* node) {
        if (node->sType == 1000207001u) {
            struct TimelineProperties { u32 type; void* next; u64 difference; };
            reinterpret_cast<TimelineProperties*>(node)->difference = ef.max_timeline_difference;
        }
        return true;
    });
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceFeatures2(VkPhysicalDevice pd, VkPhysicalDeviceFeatures2Abi* pFeatures) {
    if (!pFeatures) return;
    std::memset(&pFeatures->features, 0, sizeof(pFeatures->features));
    pntvk::IcdClient* c = get_client();
    if (!c || !pd) return;
    pntvk::PhysicalDeviceFeaturesExtPayload ef{};
    if (!c->get_physical_device_features_ext(handle_of(pd), ef)) return;
    for (uint32_t i = 0; i < 55u; ++i) {
        pFeatures->features.fields[i] = (ef.bridge_core_lo & (1ull << i)) ? 1u : 0u;
    }
    (void)pntvk::abi::walk_pnext(
        reinterpret_cast<pntvk::abi::VkBaseOutStructureAbi*>(pFeatures->pNext),
        [&](pntvk::abi::VkBaseOutStructureAbi* node) -> bool {
            const auto info = feature_node(node->sType);
            if (info.mask) {
                auto* fields = reinterpret_cast<u32*>(node + 1);
                for (u32 i = 0; i < info.count; ++i)
                    fields[i] = !!(ef.bridge_ext_flags & info.mask & (1ull << (i + info.shift)));
                return true;
            }
            switch (node->sType) {
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES: {
                auto* vk11 = reinterpret_cast<pntvk::abi::VkPhysicalDeviceVulkan11FeaturesAbi*>(node);
                for (uint32_t i = 0; i < 12u; ++i) {
                    vk11->fields[i] = (ef.bridge_vk11 & (1ull << i)) ? 1u : 0u;
                }
                break;
            }
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES: {
                auto* vk12 = reinterpret_cast<pntvk::abi::VkPhysicalDeviceVulkan12FeaturesAbi*>(node);
                for (uint32_t i = 0; i < 47u; ++i) {
                    vk12->fields[i] = (ef.bridge_vk12 & (1ull << i)) ? 1u : 0u;
                }
                break;
            }
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES: {
                auto* vk13 = reinterpret_cast<pntvk::abi::VkPhysicalDeviceVulkan13FeaturesAbi*>(node);
                for (uint32_t i = 0; i < 15u; ++i) {
                    vk13->fields[i] = (ef.bridge_vk13 & (1ull << i)) ? 1u : 0u;
                }
                break;
            }
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES: {
                auto* sdp = reinterpret_cast<pntvk::abi::VkPhysicalDeviceShaderDrawParametersFeaturesAbi*>(node);
                sdp->shaderDrawParameters = (ef.bridge_ext_flags & pntvk::kExtFeatShaderDrawParameters) ? 1u : 0u;
                break;
            }
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT: {
                auto* rob2 = reinterpret_cast<pntvk::abi::VkPhysicalDeviceRobustness2FeaturesExtAbi*>(node);
                for (uint32_t i = 0; i < 3u; ++i) {
                    rob2->fields[i] = (ef.bridge_rob2 & (1ull << i)) ? 1u : 0u;
                }
                break;
            }
            default:
                // Per Vulkan specification, leave unrecognized pNext structures completely untouched.
                break;
            }
            return true;
        });
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceMemoryProperties2(VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties2Abi* pMem) {
    if (!pMem) return;
    pnt_vkGetPhysicalDeviceMemoryProperties(pd, &pMem->memoryProperties);
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceQueueFamilyProperties2(VkPhysicalDevice pd, uint32_t* pCount,
                                                              VkQueueFamilyProperties2Abi* pProps) {
    if (!pCount) return;
    if (!pProps) {
        pnt_vkGetPhysicalDeviceQueueFamilyProperties(pd, pCount, nullptr);
        return;
    }
    std::vector<VkQueueFamilyProperties> tmp(*pCount);
    uint32_t n = *pCount;
    pnt_vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, tmp.data());
    for (uint32_t i = 0; i < n; ++i) pProps[i].queueFamilyProperties = tmp[i];
    *pCount = n;
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceFormatProperties2(VkPhysicalDevice pd, uint32_t format,
                                                       VkFormatProperties2Abi* pFormatProperties) {
    if (!pFormatProperties) return;
    pnt_vkGetPhysicalDeviceFormatProperties(pd, format, &pFormatProperties->formatProperties);
}

VkResult VKAPI_CALL pnt_vkGetPhysicalDeviceImageFormatProperties2(VkPhysicalDevice pd,
                                                                  const VkPhysicalDeviceImageFormatInfo2Abi* pInfo,
                                                                  VkImageFormatProperties2Abi* pProps) {
    if (!pInfo || !pProps) return VK_ERROR_INITIALIZATION_FAILED;
    return pnt_vkGetPhysicalDeviceImageFormatProperties(pd, pInfo->format, pInfo->type, pInfo->tiling,
                                                        pInfo->usage, pInfo->flags, &pProps->imageFormatProperties);
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceSparseImageFormatProperties2(VkPhysicalDevice, const void*,
                                                                    uint32_t* pPropertyCount, void*) {
    if (pPropertyCount) *pPropertyCount = 0;
}

VkResult VKAPI_CALL pnt_vkGetPhysicalDeviceSurfaceCapabilities2KHR(VkPhysicalDevice pd,
                                                                   const VkPhysicalDeviceSurfaceInfo2KHRAbi* pInfo,
                                                                   VkSurfaceCapabilities2KHRAbi* pCaps) {
    if (!pd || !pInfo || !pCaps) return VK_ERROR_INITIALIZATION_FAILED;
    return pnt_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, pInfo->surface, &pCaps->surfaceCapabilities);
}

VkResult VKAPI_CALL pnt_vkGetPhysicalDeviceSurfaceFormats2KHR(VkPhysicalDevice pd,
                                                              const VkPhysicalDeviceSurfaceInfo2KHRAbi* pInfo,
                                                              uint32_t* pCount, VkSurfaceFormat2KHRAbi* pFormats) {
    if (!pd || !pInfo || !pCount) return VK_ERROR_INITIALIZATION_FAILED;
    if (!pFormats) return pnt_vkGetPhysicalDeviceSurfaceFormatsKHR(pd, pInfo->surface, pCount, nullptr);
    std::vector<VkSurfaceFormatKHRAbi> tmp(*pCount);
    uint32_t n = *pCount;
    const VkResult r = pnt_vkGetPhysicalDeviceSurfaceFormatsKHR(pd, pInfo->surface, &n, tmp.data());
    if (r == VK_SUCCESS || r == VK_INCOMPLETE) {
        for (uint32_t i = 0; i < n; ++i) pFormats[i].surfaceFormat = tmp[i];
        *pCount = n;
    }
    return r;
}

VkResult VKAPI_CALL pnt_vkEnumerateDeviceExtensionProperties(VkPhysicalDevice pd, const char* pLayerName,
                                                             uint32_t* pCount, VkExtensionProperties* pProps) {
    if (pLayerName) return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (!pd || !pCount) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    std::vector<pntvk::ExtensionPropertyPayload> exts;
    if (!c->enumerate_device_extensions(handle_of(pd), exts)) return VK_ERROR_DEVICE_LOST;
    if (!pProps) {
        *pCount = static_cast<uint32_t>(exts.size());
        return VK_SUCCESS;
    }
    const uint32_t copy = std::min<uint32_t>(*pCount, static_cast<uint32_t>(exts.size()));
    for (uint32_t i = 0; i < copy; ++i) {
        std::memset(&pProps[i], 0, sizeof(VkExtensionProperties));
        std::strncpy(pProps[i].extensionName, exts[i].name, sizeof(pProps[i].extensionName) - 1);
        pProps[i].specVersion = exts[i].spec_version;
    }
    *pCount = copy;
    return copy < exts.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkEnumerateInstanceLayerProperties(uint32_t* pCount, void*) {
    if (!pCount) return VK_ERROR_INITIALIZATION_FAILED;
    *pCount = 0;
    return VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkEnumerateDeviceLayerProperties(VkPhysicalDevice, uint32_t* pCount, void*) {
    if (pCount) *pCount = 0;
    return VK_SUCCESS;
}

PFN_vkVoidFunction lookup_proc(const char* name);

PFN_vkVoidFunction VKAPI_CALL pnt_vkGetInstanceProcAddr(VkInstance, const char* pName) {
    return lookup_proc(pName);
}

PFN_vkVoidFunction lookup_proc(const char* name) {
    if (!name) return nullptr;
    if (std::strcmp(name, "vkGetInstanceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetInstanceProcAddr);
    if (std::strcmp(name, "vkEnumerateInstanceVersion") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumerateInstanceVersion);
    if (std::strcmp(name, "vkEnumerateInstanceLayerProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumerateInstanceLayerProperties);
    if (std::strcmp(name, "vkEnumerateInstanceExtensionProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumerateInstanceExtensionProperties);
    if (std::strcmp(name, "vkCreateInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateInstance);
    if (std::strcmp(name, "vkDestroyInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyInstance);
    if (std::strcmp(name, "vkCreateDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateDevice);
    if (std::strcmp(name, "vkDestroyDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyDevice);
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetDeviceProcAddr);
    if (std::strcmp(name, "vkEnumeratePhysicalDevices") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumeratePhysicalDevices);
    if (std::strcmp(name, "vkGetPhysicalDeviceProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceProperties);
    if (std::strcmp(name, "vkGetPhysicalDeviceFeatures") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceFeatures);
    if (std::strcmp(name, "vkGetPhysicalDeviceMemoryProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceMemoryProperties);
    if (std::strcmp(name, "vkGetPhysicalDeviceQueueFamilyProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceQueueFamilyProperties);
    if (std::strcmp(name, "vkGetPhysicalDeviceFormatProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceFormatProperties);
    if (std::strcmp(name, "vkGetPhysicalDeviceImageFormatProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceImageFormatProperties);
    if (std::strcmp(name, "vkGetPhysicalDeviceSparseImageFormatProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceSparseImageFormatProperties);
    if (std::strcmp(name, "vkGetPhysicalDeviceProperties2") == 0 ||
        std::strcmp(name, "vkGetPhysicalDeviceProperties2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceProperties2);
    if (std::strcmp(name, "vkGetPhysicalDeviceFeatures2") == 0 ||
        std::strcmp(name, "vkGetPhysicalDeviceFeatures2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceFeatures2);
    if (std::strcmp(name, "vkGetPhysicalDeviceMemoryProperties2") == 0 ||
        std::strcmp(name, "vkGetPhysicalDeviceMemoryProperties2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceMemoryProperties2);
    if (std::strcmp(name, "vkGetPhysicalDeviceQueueFamilyProperties2") == 0 ||
        std::strcmp(name, "vkGetPhysicalDeviceQueueFamilyProperties2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceQueueFamilyProperties2);
    if (std::strcmp(name, "vkGetPhysicalDeviceFormatProperties2") == 0 ||
        std::strcmp(name, "vkGetPhysicalDeviceFormatProperties2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceFormatProperties2);
    if (std::strcmp(name, "vkGetPhysicalDeviceImageFormatProperties2") == 0 ||
        std::strcmp(name, "vkGetPhysicalDeviceImageFormatProperties2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceImageFormatProperties2);
    if (std::strcmp(name, "vkGetPhysicalDeviceSparseImageFormatProperties2") == 0 ||
        std::strcmp(name, "vkGetPhysicalDeviceSparseImageFormatProperties2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceSparseImageFormatProperties2);
    if (std::strcmp(name, "vkEnumerateDeviceExtensionProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumerateDeviceExtensionProperties);
    if (std::strcmp(name, "vkEnumerateDeviceLayerProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumerateDeviceLayerProperties);
    if (std::strcmp(name, "vkCreateShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateShaderModule);
    if (std::strcmp(name, "vkDestroyShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyShaderModule);
    if (std::strcmp(name, "vkCreateBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateBuffer);
    if (std::strcmp(name, "vkDestroyBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyBuffer);
    if (std::strcmp(name, "vkGetBufferMemoryRequirements") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetBufferMemoryRequirements);
    if (std::strcmp(name, "vkAllocateMemory") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkAllocateMemory);
    if (std::strcmp(name, "vkFreeMemory") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkFreeMemory);
    if (std::strcmp(name, "vkBindBufferMemory") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkBindBufferMemory);
    if (std::strcmp(name, "vkCreateImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateImage);
    if (std::strcmp(name, "vkDestroyImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyImage);
    if (std::strcmp(name, "vkGetImageMemoryRequirements") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetImageMemoryRequirements);
    if (std::strcmp(name, "vkBindImageMemory") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkBindImageMemory);
    if (std::strcmp(name, "vkCreateImageView") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateImageView);
    if (std::strcmp(name, "vkDestroyImageView") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyImageView);
    if (std::strcmp(name, "vkCreateFence") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateFence);
    if (std::strcmp(name, "vkDestroyFence") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyFence);
    if (std::strcmp(name, "vkGetFenceStatus") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetFenceStatus);
    if (std::strcmp(name, "vkWaitForFences") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkWaitForFences);
    if (std::strcmp(name, "vkResetFences") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkResetFences);
    if (!std::strcmp(name, "vkGetSemaphoreCounterValue") || !std::strcmp(name, "vkGetSemaphoreCounterValueKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetSemaphoreCounterValue);
    if (!std::strcmp(name, "vkSignalSemaphore") || !std::strcmp(name, "vkSignalSemaphoreKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkSignalSemaphore);
    if (!std::strcmp(name, "vkWaitSemaphores") || !std::strcmp(name, "vkWaitSemaphoresKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkWaitSemaphores);
    if (!std::strcmp(name, "vkCreateQueryPool"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateQueryPool);
    if (!std::strcmp(name, "vkDestroyQueryPool"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyQueryPool);
    if (!std::strcmp(name, "vkResetQueryPool") || !std::strcmp(name, "vkResetQueryPoolEXT"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkResetQueryPool);
    if (!std::strcmp(name, "vkCmdResetQueryPool"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdResetQueryPool);
    if (!std::strcmp(name, "vkCmdBeginQuery"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBeginQuery);
    if (!std::strcmp(name, "vkCmdEndQuery"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdEndQuery);
    if (!std::strcmp(name, "vkCmdWriteTimestamp"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdWriteTimestamp);
    if (!std::strcmp(name, "vkCmdCopyQueryPoolResults"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyQueryPoolResults);
    if (!std::strcmp(name, "vkGetQueryPoolResults"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetQueryPoolResults);
    if (!std::strcmp(name, "vkQueueSubmit2") || !std::strcmp(name, "vkQueueSubmit2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkQueueSubmit2);
    if (!std::strcmp(name, "vkCmdWriteTimestamp2") || !std::strcmp(name, "vkCmdWriteTimestamp2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdWriteTimestamp2);
    if (!std::strcmp(name, "vkCmdPipelineBarrier2") || !std::strcmp(name, "vkCmdPipelineBarrier2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdPipelineBarrier2);
    if (!std::strcmp(name, "vkCreateEvent"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateEvent);
    if (!std::strcmp(name, "vkDestroyEvent"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyEvent);
    if (!std::strcmp(name, "vkSetEvent"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkSetEvent);
    if (!std::strcmp(name, "vkResetEvent"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkResetEvent);
    if (!std::strcmp(name, "vkGetEventStatus"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetEventStatus);
    if (!std::strcmp(name, "vkCmdSetEvent2") || !std::strcmp(name, "vkCmdSetEvent2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetEvent2);
    if (!std::strcmp(name, "vkCmdResetEvent2") || !std::strcmp(name, "vkCmdResetEvent2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdResetEvent2);
    if (!std::strcmp(name, "vkCmdWaitEvents2") || !std::strcmp(name, "vkCmdWaitEvents2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdWaitEvents2);
    if (std::strcmp(name, "vkCreateSemaphore") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateSemaphore);
    if (std::strcmp(name, "vkDestroySemaphore") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroySemaphore);
    if (std::strcmp(name, "vkCreateCommandPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateCommandPool);
    if (std::strcmp(name, "vkDestroyCommandPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyCommandPool);
    if (std::strcmp(name, "vkResetCommandPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkResetCommandPool);
    if (std::strcmp(name, "vkDeviceWaitIdle") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDeviceWaitIdle);
    if (std::strcmp(name, "vkGetDeviceQueue") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetDeviceQueue);
    if (std::strcmp(name, "vkQueueWaitIdle") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkQueueWaitIdle);
    if (std::strcmp(name, "vkCreateRenderPass") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateRenderPass);
    if (std::strcmp(name, "vkDestroyRenderPass") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyRenderPass);
    if (std::strcmp(name, "vkCreateFramebuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateFramebuffer);
    if (std::strcmp(name, "vkDestroyFramebuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyFramebuffer);
    if (std::strcmp(name, "vkCreatePipelineLayout") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreatePipelineLayout);
    if (std::strcmp(name, "vkDestroyPipelineLayout") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyPipelineLayout);
    if (std::strcmp(name, "vkCreateGraphicsPipelines") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateGraphicsPipelines);
    if (std::strcmp(name, "vkDestroyPipeline") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyPipeline);
    if (std::strcmp(name, "vkAllocateCommandBuffers") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkAllocateCommandBuffers);
    if (std::strcmp(name, "vkFreeCommandBuffers") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkFreeCommandBuffers);
    if (std::strcmp(name, "vkBeginCommandBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkBeginCommandBuffer);
    if (std::strcmp(name, "vkEndCommandBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEndCommandBuffer);
    if (std::strcmp(name, "vkCmdBeginRenderPass") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBeginRenderPass);
    if (std::strcmp(name, "vkCmdEndRenderPass") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdEndRenderPass);
    if (std::strcmp(name, "vkCmdBindPipeline") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBindPipeline);
    if (std::strcmp(name, "vkCmdDraw") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDraw);
    if (std::strcmp(name, "vkCmdDrawIndexed") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDrawIndexed);
    if (std::strcmp(name, "vkCmdDrawIndirect") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDrawIndirect);
    if (std::strcmp(name, "vkCmdDrawIndexedIndirect") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDrawIndexedIndirect);
    if (std::strcmp(name, "vkQueueSubmit") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkQueueSubmit);
    if (std::strcmp(name, "vkCmdCopyImageToBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyImageToBuffer);
    if (std::strcmp(name, "vkMapMemory") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkMapMemory);
    if (std::strcmp(name, "vkUnmapMemory") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkUnmapMemory);
    if (std::strcmp(name, "vkCmdBindVertexBuffers") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBindVertexBuffers);
    if (std::strcmp(name, "vkCmdBindIndexBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBindIndexBuffer);
    if (std::strcmp(name, "vkCmdCopyBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyBuffer);
    if (!std::strcmp(name, "vkCmdBeginRendering") || !std::strcmp(name, "vkCmdBeginRenderingKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBeginRendering);
    if (!std::strcmp(name, "vkCmdEndRendering") || !std::strcmp(name, "vkCmdEndRenderingKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdEndRendering);
    if (!std::strcmp(name, "vkCmdSetBlendConstants"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetBlendConstants);
    if (!std::strcmp(name, "vkCmdSetStencilReference"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetStencilReference);
    if (!std::strcmp(name, "vkCmdSetStencilCompareMask"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetStencilCompareMask);
    if (!std::strcmp(name, "vkCmdSetStencilWriteMask"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetStencilWriteMask);
    if (!std::strcmp(name, "vkCreateComputePipelines")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateComputePipelines);
    if (!std::strcmp(name, "vkCmdDispatch")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDispatch);
    if (!std::strcmp(name, "vkCmdDispatchIndirect")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDispatchIndirect);
    if (!std::strcmp(name, "vkCreateBufferView")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateBufferView);
    if (!std::strcmp(name, "vkDestroyBufferView")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyBufferView);
    if (!std::strcmp(name, "vkCmdCopyImage")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyImage);
    if (!std::strcmp(name, "vkCmdBlitImage")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBlitImage);
    if (!std::strcmp(name, "vkCmdResolveImage")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdResolveImage);
    if (!std::strcmp(name, "vkCmdClearColorImage")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdClearColorImage);
    if (!std::strcmp(name, "vkCmdClearDepthStencilImage")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdClearDepthStencilImage);
    if (!std::strcmp(name, "vkCmdFillBuffer")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdFillBuffer);
    if (!std::strcmp(name, "vkCmdUpdateBuffer")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdUpdateBuffer);
    if (!std::strcmp(name, "vkCmdCopyBuffer2") || !std::strcmp(name, "vkCmdCopyBuffer2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyBuffer2);
    if (!std::strcmp(name, "vkCmdCopyImage2") || !std::strcmp(name, "vkCmdCopyImage2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyImage2);
    if (!std::strcmp(name, "vkCmdBlitImage2") || !std::strcmp(name, "vkCmdBlitImage2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBlitImage2);
    if (!std::strcmp(name, "vkCmdResolveImage2") || !std::strcmp(name, "vkCmdResolveImage2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdResolveImage2);
    if (!std::strcmp(name, "vkCmdCopyBufferToImage2") || !std::strcmp(name, "vkCmdCopyBufferToImage2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyBufferToImage2);
    if (!std::strcmp(name, "vkCmdCopyImageToBuffer2") || !std::strcmp(name, "vkCmdCopyImageToBuffer2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyImageToBuffer2);
    if (!std::strcmp(name, "vkCmdPushConstants"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdPushConstants);
    if (std::strcmp(name, "vkCmdSetViewport") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetViewport);
    if (std::strcmp(name, "vkCmdSetScissor") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetScissor);
    if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceSupportKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceSurfaceSupportKHR);
    if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceFormatsKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceSurfaceFormatsKHR);
    if (std::strcmp(name, "vkGetPhysicalDeviceSurfacePresentModesKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceSurfacePresentModesKHR);
    if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilities2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceSurfaceCapabilities2KHR);
    if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceFormats2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceSurfaceFormats2KHR);
    if (std::strcmp(name, "vkGetPhysicalDeviceWin32PresentationSupportKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceWin32PresentationSupportKHR);
    if (std::strcmp(name, "vkCreateWin32SurfaceKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateWin32SurfaceKHR);
    if (std::strcmp(name, "vkDestroySurfaceKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroySurfaceKHR);
    if (std::strcmp(name, "vkCreateSwapchainKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateSwapchainKHR);
    if (std::strcmp(name, "vkDestroySwapchainKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroySwapchainKHR);
    if (std::strcmp(name, "vkGetSwapchainImagesKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetSwapchainImagesKHR);
    if (std::strcmp(name, "vkAcquireNextImageKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkAcquireNextImageKHR);
    if (std::strcmp(name, "vkQueuePresentKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkQueuePresentKHR);
    if (std::strcmp(name, "vkCreateSampler") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateSampler);
    if (std::strcmp(name, "vkDestroySampler") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroySampler);
    if (std::strcmp(name, "vkCreateDescriptorSetLayout") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateDescriptorSetLayout);
    if (std::strcmp(name, "vkDestroyDescriptorSetLayout") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyDescriptorSetLayout);
    if (std::strcmp(name, "vkCreateDescriptorPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateDescriptorPool);
    if (std::strcmp(name, "vkDestroyDescriptorPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyDescriptorPool);
    if (std::strcmp(name, "vkResetDescriptorPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkResetDescriptorPool);
    if (std::strcmp(name, "vkAllocateDescriptorSets") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkAllocateDescriptorSets);
    if (std::strcmp(name, "vkFreeDescriptorSets") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkFreeDescriptorSets);
    if (std::strcmp(name, "vkUpdateDescriptorSets") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkUpdateDescriptorSets);
    if (std::strcmp(name, "vkCmdBindDescriptorSets") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBindDescriptorSets);
    if (std::strcmp(name, "vkCmdCopyBufferToImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyBufferToImage);
    if (std::strcmp(name, "vkCmdPipelineBarrier") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdPipelineBarrier);
    if (std::strcmp(name, "vk_pntRunTriangleTest") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkRunTriangleTest);
    return nullptr;
}

}  // namespace

extern "C" {

VkResult VKAPI_CALL vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t* pSupportedVersion) {
    if (!pSupportedVersion) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (*pSupportedVersion > kSupportedIcdVersion) *pSupportedVersion = kSupportedIcdVersion;
    return VK_SUCCESS;
}

PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char* pName) {
    return lookup_proc(pName);
}

PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(VkInstance, const char* pName) {
    return lookup_proc(pName);
}

}  // extern "C"
