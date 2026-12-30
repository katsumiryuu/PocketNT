#pragma once

// Exact Khronos Vulkan 1.0 VkPhysicalDeviceLimits / VkPhysicalDeviceProperties ABI layouts
// (matches vulkan_core.h) and explicit conversion from the daemon's fixed-width 64-bit wire
// payload (PhysicalDevicePropsPayload::limits[504]) into the guest ABI layout.
//
// Why this exists:
// - VkPhysicalDeviceLimits contains `size_t minMemoryMapAlignment`.
// - On 64-bit targets (Android ARM64, Windows ARM64/x64): sizeof(Limits) == 504, align == 8,
//   minMemoryMapAlignment at +304, sizeof(Properties) == 824, sizeof(Properties2) == 840.
// - On 32-bit x86 Windows (pntvk32.dll -> SysWOW64/pntvk.dll): sizeof(Limits) == 496, align == 8,
//   minMemoryMapAlignment at +300, sizeof(Properties) == 816, sizeof(Properties2) == 824.
// Never raw-memcpy the 64-bit wire buffer into a 32-bit guest struct.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace pntvk::abi {

template <typename SizeT>
struct VkPhysicalDeviceLimitsLayout {
    uint32_t maxImageDimension1D;
    uint32_t maxImageDimension2D;
    uint32_t maxImageDimension3D;
    uint32_t maxImageDimensionCube;
    uint32_t maxImageArrayLayers;
    uint32_t maxTexelBufferElements;
    uint32_t maxUniformBufferRange;
    uint32_t maxStorageBufferRange;
    uint32_t maxPushConstantsSize;
    uint32_t maxMemoryAllocationCount;
    uint32_t maxSamplerAllocationCount;
    uint64_t bufferImageGranularity;
    uint64_t sparseAddressSpaceSize;
    uint32_t maxBoundDescriptorSets;
    uint32_t maxPerStageDescriptorSamplers;
    uint32_t maxPerStageDescriptorUniformBuffers;
    uint32_t maxPerStageDescriptorStorageBuffers;
    uint32_t maxPerStageDescriptorSampledImages;
    uint32_t maxPerStageDescriptorStorageImages;
    uint32_t maxPerStageDescriptorInputAttachments;
    uint32_t maxPerStageResources;
    uint32_t maxDescriptorSetSamplers;
    uint32_t maxDescriptorSetUniformBuffers;
    uint32_t maxDescriptorSetUniformBuffersDynamic;
    uint32_t maxDescriptorSetStorageBuffers;
    uint32_t maxDescriptorSetStorageBuffersDynamic;
    uint32_t maxDescriptorSetSampledImages;
    uint32_t maxDescriptorSetStorageImages;
    uint32_t maxDescriptorSetInputAttachments;
    uint32_t maxVertexInputAttributes;
    uint32_t maxVertexInputBindings;
    uint32_t maxVertexInputAttributeOffset;
    uint32_t maxVertexInputBindingStride;
    uint32_t maxVertexOutputComponents;
    uint32_t maxTessellationGenerationLevel;
    uint32_t maxTessellationPatchSize;
    uint32_t maxTessellationControlPerVertexInputComponents;
    uint32_t maxTessellationControlPerVertexOutputComponents;
    uint32_t maxTessellationControlPerPatchOutputComponents;
    uint32_t maxTessellationControlTotalOutputComponents;
    uint32_t maxTessellationEvaluationInputComponents;
    uint32_t maxTessellationEvaluationOutputComponents;
    uint32_t maxGeometryShaderInvocations;
    uint32_t maxGeometryInputComponents;
    uint32_t maxGeometryOutputComponents;
    uint32_t maxGeometryOutputVertices;
    uint32_t maxGeometryTotalOutputComponents;
    uint32_t maxFragmentInputComponents;
    uint32_t maxFragmentOutputAttachments;
    uint32_t maxFragmentDualSrcAttachments;
    uint32_t maxFragmentCombinedOutputResources;
    uint32_t maxComputeSharedMemorySize;
    uint32_t maxComputeWorkGroupCount[3];
    uint32_t maxComputeWorkGroupInvocations;
    uint32_t maxComputeWorkGroupSize[3];
    uint32_t subPixelPrecisionBits;
    uint32_t subTexelPrecisionBits;
    uint32_t mipmapPrecisionBits;
    uint32_t maxDrawIndexedIndexValue;
    uint32_t maxDrawIndirectCount;
    float maxSamplerLodBias;
    float maxSamplerAnisotropy;
    uint32_t maxViewports;
    uint32_t maxViewportDimensions[2];
    float viewportBoundsRange[2];
    uint32_t viewportSubPixelBits;
    SizeT minMemoryMapAlignment;
    uint64_t minTexelBufferOffsetAlignment;
    uint64_t minUniformBufferOffsetAlignment;
    uint64_t minStorageBufferOffsetAlignment;
    int32_t minTexelOffset;
    uint32_t maxTexelOffset;
    int32_t minTexelGatherOffset;
    uint32_t maxTexelGatherOffset;
    float minInterpolationOffset;
    float maxInterpolationOffset;
    uint32_t subPixelInterpolationOffsetBits;
    uint32_t maxFramebufferWidth;
    uint32_t maxFramebufferHeight;
    uint32_t maxFramebufferLayers;
    uint32_t framebufferColorSampleCounts;
    uint32_t framebufferDepthSampleCounts;
    uint32_t framebufferStencilSampleCounts;
    uint32_t framebufferNoAttachmentsSampleCounts;
    uint32_t maxColorAttachments;
    uint32_t sampledImageColorSampleCounts;
    uint32_t sampledImageIntegerSampleCounts;
    uint32_t sampledImageDepthSampleCounts;
    uint32_t sampledImageStencilSampleCounts;
    uint32_t storageImageSampleCounts;
    uint32_t maxSampleMaskWords;
    uint32_t timestampComputeAndGraphics;
    float timestampPeriod;
    uint32_t maxClipDistances;
    uint32_t maxCullDistances;
    uint32_t maxCombinedClipAndCullDistances;
    uint32_t discreteQueuePriorities;
    float pointSizeRange[2];
    float lineWidthRange[2];
    float pointSizeGranularity;
    float lineWidthGranularity;
    uint32_t strictLines;
    uint32_t standardSampleLocations;
    uint64_t optimalBufferCopyOffsetAlignment;
    uint64_t optimalBufferCopyRowPitchAlignment;
    uint64_t nonCoherentAtomSize;
};

struct VkPhysicalDeviceSparsePropertiesLayout {
    uint32_t residencyStandard2DBlockShape;
    uint32_t residencyStandard2DMultisampleBlockShape;
    uint32_t residencyStandard3DBlockShape;
    uint32_t residencyAlignedMipSize;
    uint32_t residencyNonResidentStrict;
};

template <typename SizeT>
struct VkPhysicalDevicePropertiesLayout {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t deviceType;
    char deviceName[256];
    uint8_t pipelineCacheUUID[16];
    VkPhysicalDeviceLimitsLayout<SizeT> limits;
    VkPhysicalDeviceSparsePropertiesLayout sparseProperties;
};

using VkPhysicalDeviceLimits64 = VkPhysicalDeviceLimitsLayout<uint64_t>;
using VkPhysicalDeviceLimits32 = VkPhysicalDeviceLimitsLayout<uint32_t>;
using VkPhysicalDeviceProperties64 = VkPhysicalDevicePropertiesLayout<uint64_t>;
using VkPhysicalDeviceProperties32 = VkPhysicalDevicePropertiesLayout<uint32_t>;

// Fixed-width 64-bit wire layout validation (matches Android ARM64 & Windows x64/ARM64).
static_assert(sizeof(VkPhysicalDeviceLimits64) == 504);
static_assert(alignof(VkPhysicalDeviceLimits64) == 8);
static_assert(offsetof(VkPhysicalDeviceLimits64, maxImageDimension2D) == 4);
static_assert(offsetof(VkPhysicalDeviceLimits64, maxPushConstantsSize) == 32);
static_assert(offsetof(VkPhysicalDeviceLimits64, bufferImageGranularity) == 48);
static_assert(offsetof(VkPhysicalDeviceLimits64, sparseAddressSpaceSize) == 56);
static_assert(offsetof(VkPhysicalDeviceLimits64, maxBoundDescriptorSets) == 64);
static_assert(offsetof(VkPhysicalDeviceLimits64, minMemoryMapAlignment) == 304);
static_assert(offsetof(VkPhysicalDeviceLimits64, minTexelBufferOffsetAlignment) == 312);
static_assert(offsetof(VkPhysicalDeviceLimits64, minUniformBufferOffsetAlignment) == 320);
static_assert(offsetof(VkPhysicalDeviceLimits64, minStorageBufferOffsetAlignment) == 328);
static_assert(offsetof(VkPhysicalDeviceLimits64, storageImageSampleCounts) == 412);
static_assert(offsetof(VkPhysicalDeviceLimits64, optimalBufferCopyOffsetAlignment) == 480);
static_assert(offsetof(VkPhysicalDeviceLimits64, optimalBufferCopyRowPitchAlignment) == 488);
static_assert(offsetof(VkPhysicalDeviceLimits64, nonCoherentAtomSize) == 496);
static_assert(sizeof(VkPhysicalDeviceSparsePropertiesLayout) == 20);
static_assert(sizeof(VkPhysicalDeviceProperties64) == 824);
static_assert(alignof(VkPhysicalDeviceProperties64) == 8);
static_assert(offsetof(VkPhysicalDeviceProperties64, deviceName) == 20);
static_assert(offsetof(VkPhysicalDeviceProperties64, pipelineCacheUUID) == 276);
static_assert(offsetof(VkPhysicalDeviceProperties64, limits) == 296);
static_assert(offsetof(VkPhysicalDeviceProperties64, sparseProperties) == 800);

// Official Khronos x86-32 layout validation (matches Windows x86 vulkan_core.h).
static_assert(sizeof(VkPhysicalDeviceLimits32) == 496);
static_assert(alignof(VkPhysicalDeviceLimits32) == 8);
static_assert(offsetof(VkPhysicalDeviceLimits32, maxImageDimension2D) == 4);
static_assert(offsetof(VkPhysicalDeviceLimits32, maxPushConstantsSize) == 32);
static_assert(offsetof(VkPhysicalDeviceLimits32, bufferImageGranularity) == 48);
static_assert(offsetof(VkPhysicalDeviceLimits32, sparseAddressSpaceSize) == 56);
static_assert(offsetof(VkPhysicalDeviceLimits32, maxBoundDescriptorSets) == 64);
static_assert(offsetof(VkPhysicalDeviceLimits32, minMemoryMapAlignment) == 300);
static_assert(offsetof(VkPhysicalDeviceLimits32, minTexelBufferOffsetAlignment) == 304);
static_assert(offsetof(VkPhysicalDeviceLimits32, minUniformBufferOffsetAlignment) == 312);
static_assert(offsetof(VkPhysicalDeviceLimits32, minStorageBufferOffsetAlignment) == 320);
static_assert(offsetof(VkPhysicalDeviceLimits32, storageImageSampleCounts) == 404);
static_assert(offsetof(VkPhysicalDeviceLimits32, optimalBufferCopyOffsetAlignment) == 472);
static_assert(offsetof(VkPhysicalDeviceLimits32, optimalBufferCopyRowPitchAlignment) == 480);
static_assert(offsetof(VkPhysicalDeviceLimits32, nonCoherentAtomSize) == 488);
static_assert(sizeof(VkPhysicalDeviceProperties32) == 816);
static_assert(alignof(VkPhysicalDeviceProperties32) == 8);
static_assert(offsetof(VkPhysicalDeviceProperties32, deviceName) == 20);
static_assert(offsetof(VkPhysicalDeviceProperties32, pipelineCacheUUID) == 276);
static_assert(offsetof(VkPhysicalDeviceProperties32, limits) == 296);
static_assert(offsetof(VkPhysicalDeviceProperties32, sparseProperties) == 792);

// Convert minMemoryMapAlignment from fixed-width uint64_t to target size_t without silently
// truncating an >UINT32_MAX value to 0. If overflow occurs on 32-bit, clamp to the largest
// power-of-two representable value (0x80000000u) to preserve Vulkan's power-of-two invariant.
template <typename DstSizeT>
inline DstSizeT convert_min_memory_map_alignment(uint64_t v, bool* clamped = nullptr) {
    constexpr uint64_t kMax = static_cast<uint64_t>(std::numeric_limits<DstSizeT>::max());
    if (v > kMax) {
        if (clamped) *clamped = true;
        return static_cast<DstSizeT>(DstSizeT{1} << (sizeof(DstSizeT) * 8 - 1));
    }
    if (clamped) *clamped = false;
    return static_cast<DstSizeT>(v);
}

// Explicit field-by-field conversion from the daemon's 504-byte fixed-width 64-bit wire buffer
// into the guest architecture's Khronos VkPhysicalDeviceLimits layout.
template <typename DstSizeT>
inline void convert_limits_from_wire64(const uint8_t wire[504],
                                       VkPhysicalDeviceLimitsLayout<DstSizeT>& dst,
                                       bool* alignment_clamped = nullptr) {
    VkPhysicalDeviceLimits64 src{};
    std::memcpy(&src, wire, sizeof(src));
    std::memset(&dst, 0, sizeof(dst));

    dst.maxImageDimension1D = src.maxImageDimension1D;
    dst.maxImageDimension2D = src.maxImageDimension2D;
    dst.maxImageDimension3D = src.maxImageDimension3D;
    dst.maxImageDimensionCube = src.maxImageDimensionCube;
    dst.maxImageArrayLayers = src.maxImageArrayLayers;
    dst.maxTexelBufferElements = src.maxTexelBufferElements;
    dst.maxUniformBufferRange = src.maxUniformBufferRange;
    dst.maxStorageBufferRange = src.maxStorageBufferRange;
    dst.maxPushConstantsSize = src.maxPushConstantsSize;
    dst.maxMemoryAllocationCount = src.maxMemoryAllocationCount;
    dst.maxSamplerAllocationCount = src.maxSamplerAllocationCount;
    dst.bufferImageGranularity = src.bufferImageGranularity;
    dst.sparseAddressSpaceSize = src.sparseAddressSpaceSize;
    dst.maxBoundDescriptorSets = src.maxBoundDescriptorSets;
    dst.maxPerStageDescriptorSamplers = src.maxPerStageDescriptorSamplers;
    dst.maxPerStageDescriptorUniformBuffers = src.maxPerStageDescriptorUniformBuffers;
    dst.maxPerStageDescriptorStorageBuffers = src.maxPerStageDescriptorStorageBuffers;
    dst.maxPerStageDescriptorSampledImages = src.maxPerStageDescriptorSampledImages;
    dst.maxPerStageDescriptorStorageImages = src.maxPerStageDescriptorStorageImages;
    dst.maxPerStageDescriptorInputAttachments = src.maxPerStageDescriptorInputAttachments;
    dst.maxPerStageResources = src.maxPerStageResources;
    dst.maxDescriptorSetSamplers = src.maxDescriptorSetSamplers;
    dst.maxDescriptorSetUniformBuffers = src.maxDescriptorSetUniformBuffers;
    dst.maxDescriptorSetUniformBuffersDynamic = src.maxDescriptorSetUniformBuffersDynamic;
    dst.maxDescriptorSetStorageBuffers = src.maxDescriptorSetStorageBuffers;
    dst.maxDescriptorSetStorageBuffersDynamic = src.maxDescriptorSetStorageBuffersDynamic;
    dst.maxDescriptorSetSampledImages = src.maxDescriptorSetSampledImages;
    dst.maxDescriptorSetStorageImages = src.maxDescriptorSetStorageImages;
    dst.maxDescriptorSetInputAttachments = src.maxDescriptorSetInputAttachments;
    dst.maxVertexInputAttributes = src.maxVertexInputAttributes;
    dst.maxVertexInputBindings = src.maxVertexInputBindings;
    dst.maxVertexInputAttributeOffset = src.maxVertexInputAttributeOffset;
    dst.maxVertexInputBindingStride = src.maxVertexInputBindingStride;
    dst.maxVertexOutputComponents = src.maxVertexOutputComponents;
    dst.maxTessellationGenerationLevel = src.maxTessellationGenerationLevel;
    dst.maxTessellationPatchSize = src.maxTessellationPatchSize;
    dst.maxTessellationControlPerVertexInputComponents = src.maxTessellationControlPerVertexInputComponents;
    dst.maxTessellationControlPerVertexOutputComponents = src.maxTessellationControlPerVertexOutputComponents;
    dst.maxTessellationControlPerPatchOutputComponents = src.maxTessellationControlPerPatchOutputComponents;
    dst.maxTessellationControlTotalOutputComponents = src.maxTessellationControlTotalOutputComponents;
    dst.maxTessellationEvaluationInputComponents = src.maxTessellationEvaluationInputComponents;
    dst.maxTessellationEvaluationOutputComponents = src.maxTessellationEvaluationOutputComponents;
    dst.maxGeometryShaderInvocations = src.maxGeometryShaderInvocations;
    dst.maxGeometryInputComponents = src.maxGeometryInputComponents;
    dst.maxGeometryOutputComponents = src.maxGeometryOutputComponents;
    dst.maxGeometryOutputVertices = src.maxGeometryOutputVertices;
    dst.maxGeometryTotalOutputComponents = src.maxGeometryTotalOutputComponents;
    dst.maxFragmentInputComponents = src.maxFragmentInputComponents;
    dst.maxFragmentOutputAttachments = src.maxFragmentOutputAttachments;
    dst.maxFragmentDualSrcAttachments = src.maxFragmentDualSrcAttachments;
    dst.maxFragmentCombinedOutputResources = src.maxFragmentCombinedOutputResources;
    dst.maxComputeSharedMemorySize = src.maxComputeSharedMemorySize;
    for (int i = 0; i < 3; ++i) dst.maxComputeWorkGroupCount[i] = src.maxComputeWorkGroupCount[i];
    dst.maxComputeWorkGroupInvocations = src.maxComputeWorkGroupInvocations;
    for (int i = 0; i < 3; ++i) dst.maxComputeWorkGroupSize[i] = src.maxComputeWorkGroupSize[i];
    dst.subPixelPrecisionBits = src.subPixelPrecisionBits;
    dst.subTexelPrecisionBits = src.subTexelPrecisionBits;
    dst.mipmapPrecisionBits = src.mipmapPrecisionBits;
    dst.maxDrawIndexedIndexValue = src.maxDrawIndexedIndexValue;
    dst.maxDrawIndirectCount = src.maxDrawIndirectCount;
    dst.maxSamplerLodBias = src.maxSamplerLodBias;
    dst.maxSamplerAnisotropy = src.maxSamplerAnisotropy;
    dst.maxViewports = src.maxViewports;
    for (int i = 0; i < 2; ++i) dst.maxViewportDimensions[i] = src.maxViewportDimensions[i];
    for (int i = 0; i < 2; ++i) dst.viewportBoundsRange[i] = src.viewportBoundsRange[i];
    dst.viewportSubPixelBits = src.viewportSubPixelBits;
    dst.minMemoryMapAlignment = convert_min_memory_map_alignment<DstSizeT>(src.minMemoryMapAlignment, alignment_clamped);
    dst.minTexelBufferOffsetAlignment = src.minTexelBufferOffsetAlignment;
    dst.minUniformBufferOffsetAlignment = src.minUniformBufferOffsetAlignment;
    dst.minStorageBufferOffsetAlignment = src.minStorageBufferOffsetAlignment;
    dst.minTexelOffset = src.minTexelOffset;
    dst.maxTexelOffset = src.maxTexelOffset;
    dst.minTexelGatherOffset = src.minTexelGatherOffset;
    dst.maxTexelGatherOffset = src.maxTexelGatherOffset;
    dst.minInterpolationOffset = src.minInterpolationOffset;
    dst.maxInterpolationOffset = src.maxInterpolationOffset;
    dst.subPixelInterpolationOffsetBits = src.subPixelInterpolationOffsetBits;
    dst.maxFramebufferWidth = src.maxFramebufferWidth;
    dst.maxFramebufferHeight = src.maxFramebufferHeight;
    dst.maxFramebufferLayers = src.maxFramebufferLayers;
    dst.framebufferColorSampleCounts = src.framebufferColorSampleCounts;
    dst.framebufferDepthSampleCounts = src.framebufferDepthSampleCounts;
    dst.framebufferStencilSampleCounts = src.framebufferStencilSampleCounts;
    dst.framebufferNoAttachmentsSampleCounts = src.framebufferNoAttachmentsSampleCounts;
    dst.maxColorAttachments = src.maxColorAttachments;
    dst.sampledImageColorSampleCounts = src.sampledImageColorSampleCounts;
    dst.sampledImageIntegerSampleCounts = src.sampledImageIntegerSampleCounts;
    dst.sampledImageDepthSampleCounts = src.sampledImageDepthSampleCounts;
    dst.sampledImageStencilSampleCounts = src.sampledImageStencilSampleCounts;
    dst.storageImageSampleCounts = src.storageImageSampleCounts;
    dst.maxSampleMaskWords = src.maxSampleMaskWords;
    dst.timestampComputeAndGraphics = src.timestampComputeAndGraphics;
    dst.timestampPeriod = src.timestampPeriod;
    dst.maxClipDistances = src.maxClipDistances;
    dst.maxCullDistances = src.maxCullDistances;
    dst.maxCombinedClipAndCullDistances = src.maxCombinedClipAndCullDistances;
    dst.discreteQueuePriorities = src.discreteQueuePriorities;
    for (int i = 0; i < 2; ++i) dst.pointSizeRange[i] = src.pointSizeRange[i];
    for (int i = 0; i < 2; ++i) dst.lineWidthRange[i] = src.lineWidthRange[i];
    dst.pointSizeGranularity = src.pointSizeGranularity;
    dst.lineWidthGranularity = src.lineWidthGranularity;
    dst.strictLines = src.strictLines;
    dst.standardSampleLocations = src.standardSampleLocations;
    dst.optimalBufferCopyOffsetAlignment = src.optimalBufferCopyOffsetAlignment;
    dst.optimalBufferCopyRowPitchAlignment = src.optimalBufferCopyRowPitchAlignment;
    dst.nonCoherentAtomSize = src.nonCoherentAtomSize;
}

}  // namespace pntvk::abi
