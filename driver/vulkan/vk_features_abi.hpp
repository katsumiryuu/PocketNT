#pragma once

// ABI-safe Khronos Vulkan feature-query and pNext negotiation structs plus indirect draw command
// layouts for ARM64, x64 (_WIN64), and x86-32 Windows guests.
//
// No raw pointers are ever serialized across processes: the guest ICD translates pNext chains into
// fixed-width bitmasks (vk_protocol.hpp) and writes query results back strictly into caller-owned
// guest memory while leaving unknown pNext nodes untouched per the Vulkan specification.

#include <cstddef>
#include <cstdint>

namespace pntvk::abi {

constexpr uint32_t kMaxPNextDepth = 32u;

// Official Khronos sType constants.
constexpr uint32_t kSTypeVulkan11Features = 49u;
constexpr uint32_t kSTypeVulkan12Features = 51u;
constexpr uint32_t kSTypeVulkan13Features = 53u;
constexpr uint32_t kSTypeFeatures2 = 1000059000u;
constexpr uint32_t kSTypeShaderDrawParametersFeatures = 1000063000u;
constexpr uint32_t kSTypeRobustness2FeaturesExt = 1000286000u;

struct VkBaseInStructureAbi {
    uint32_t sType;
    const VkBaseInStructureAbi* pNext;
};

struct VkBaseOutStructureAbi {
    uint32_t sType;
    VkBaseOutStructureAbi* pNext;
};

struct VkPhysicalDeviceFeaturesAbi {
    uint32_t fields[55];
};

struct VkPhysicalDeviceFeatures2Abi {
    uint32_t sType;
    void* pNext;
    VkPhysicalDeviceFeaturesAbi features;
};

struct VkPhysicalDeviceVulkan11FeaturesAbi {
    uint32_t sType;
    void* pNext;
    uint32_t fields[12];  // [8]=variablePointers, [11]=shaderDrawParameters
};

struct VkPhysicalDeviceVulkan12FeaturesAbi {
    uint32_t sType;
    void* pNext;
    uint32_t fields[47];  // [1]=drawIndirectCount, [36]=hostQueryReset, [37]=timelineSemaphore, [41]=vulkanMemoryModel
};

struct VkPhysicalDeviceVulkan13FeaturesAbi {
    uint32_t sType;
    void* pNext;
    uint32_t fields[15];  // [9]=synchronization2, [12]=dynamicRendering, [14]=maintenance4
};

struct VkPhysicalDeviceShaderDrawParametersFeaturesAbi {
    uint32_t sType;
    void* pNext;
    uint32_t shaderDrawParameters;
};

struct VkPhysicalDeviceRobustness2FeaturesExtAbi {
    uint32_t sType;
    void* pNext;
    uint32_t fields[3];  // [0]=robustBufferAccess2, [1]=robustImageAccess2, [2]=nullDescriptor
};

struct VkDrawIndirectCommandAbi {
    uint32_t vertexCount;
    uint32_t instanceCount;
    uint32_t firstVertex;
    uint32_t firstInstance;
};

struct VkDrawIndexedIndirectCommandAbi {
    uint32_t indexCount;
    uint32_t instanceCount;
    uint32_t firstIndex;
    int32_t vertexOffset;
    uint32_t firstInstance;
};

static_assert(sizeof(VkPhysicalDeviceFeaturesAbi) == 220);
static_assert(sizeof(VkDrawIndirectCommandAbi) == 16);
static_assert(sizeof(VkDrawIndexedIndirectCommandAbi) == 20);

template <typename Ptr>
constexpr size_t pnext_payload_offset() {
    return sizeof(Ptr) == 8 ? 16 : 8;
}

static_assert(offsetof(VkPhysicalDeviceFeatures2Abi, features) == pnext_payload_offset<void*>());
static_assert(offsetof(VkPhysicalDeviceVulkan11FeaturesAbi, fields) == pnext_payload_offset<void*>());
static_assert(offsetof(VkPhysicalDeviceVulkan12FeaturesAbi, fields) == pnext_payload_offset<void*>());
static_assert(offsetof(VkPhysicalDeviceVulkan13FeaturesAbi, fields) == pnext_payload_offset<void*>());
static_assert(offsetof(VkPhysicalDeviceShaderDrawParametersFeaturesAbi, shaderDrawParameters) ==
              pnext_payload_offset<void*>());
static_assert(offsetof(VkPhysicalDeviceRobustness2FeaturesExtAbi, fields) == pnext_payload_offset<void*>());

#if defined(_WIN64) || defined(__LP64__)
static_assert(sizeof(VkBaseInStructureAbi) == 16);
static_assert(sizeof(VkBaseOutStructureAbi) == 16);
static_assert(sizeof(VkPhysicalDeviceFeatures2Abi) == 240);
static_assert(sizeof(VkPhysicalDeviceVulkan11FeaturesAbi) == 64);
static_assert(sizeof(VkPhysicalDeviceVulkan12FeaturesAbi) == 208);
static_assert(sizeof(VkPhysicalDeviceVulkan13FeaturesAbi) == 80);
static_assert(sizeof(VkPhysicalDeviceShaderDrawParametersFeaturesAbi) == 24);
static_assert(sizeof(VkPhysicalDeviceRobustness2FeaturesExtAbi) == 32);
#else
static_assert(sizeof(VkBaseInStructureAbi) == 8);
static_assert(sizeof(VkBaseOutStructureAbi) == 8);
static_assert(sizeof(VkPhysicalDeviceFeatures2Abi) == 228);
static_assert(sizeof(VkPhysicalDeviceVulkan11FeaturesAbi) == 56);
static_assert(sizeof(VkPhysicalDeviceVulkan12FeaturesAbi) == 196);
static_assert(sizeof(VkPhysicalDeviceVulkan13FeaturesAbi) == 68);
static_assert(sizeof(VkPhysicalDeviceShaderDrawParametersFeaturesAbi) == 12);
static_assert(sizeof(VkPhysicalDeviceRobustness2FeaturesExtAbi) == 20);
#endif

// Cycle- and depth-guarded pNext visitor. Returns false if a cycle or excessive depth is detected.
template <typename NodePtr, typename Visitor>
inline bool walk_pnext(NodePtr head, Visitor&& visit) {
    const void* seen[kMaxPNextDepth]{};
    uint32_t depth = 0;
    for (NodePtr cur = head; cur != nullptr; cur = cur->pNext) {
        if (depth >= kMaxPNextDepth) return false;
        for (uint32_t i = 0; i < depth; ++i) {
            if (seen[i] == cur) return false;
        }
        seen[depth++] = cur;
        if (!visit(cur)) return false;
    }
    return true;
}

}  // namespace pntvk::abi
