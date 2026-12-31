// Phase 1C.2 rendering test for vkCmdDrawIndirect, vkCmdDrawIndexedIndirect, multiDrawIndirect,
// negative indirect draw guards, and conditional VK_KHR_shader_draw_parameters (DrawIndex + BaseVertex).
// Verifies actual rendered pixels read back via vkCmdCopyImageToBuffer.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../../../driver/vulkan/vk_features_abi.hpp"

using Handle = void*;
using H = uint64_t;
using VkResult = int32_t;
using VkBool32 = uint32_t;
using Fn = void (*)();

constexpr uint32_t kSize = 64;
constexpr uint32_t kFmtRgba = 37;  // VK_FORMAT_R8G8B8A8_UNORM
constexpr uint32_t kUsageTransferSrc = 0x01u;
constexpr uint32_t kUsageTransferDst = 0x02u;
constexpr uint32_t kUsageIndexBuf = 0x40u;
constexpr uint32_t kUsageIndirectBuf = 0x100u;

// Validated Vulkan 1.0 SPIR-V shaders (generated via NDK 29 glslc + spirv-val --target-env vulkan1.0).
static const uint32_t kIndVert[] = {  // 1260 bytes
    0x07230203u, 0x00010000u, 0x000d000au, 0x0000003bu, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu, 0x00000001u, 0x4c534c47u,
    0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0008000fu, 0x00000000u, 0x00000004u, 0x6e69616du,
    0x00000000u, 0x0000000du, 0x00000023u, 0x00000031u, 0x00050048u, 0x0000000bu, 0x00000000u, 0x0000000bu, 0x00000000u, 0x00050048u,
    0x0000000bu, 0x00000001u, 0x0000000bu, 0x00000001u, 0x00050048u, 0x0000000bu, 0x00000002u, 0x0000000bu, 0x00000003u, 0x00050048u,
    0x0000000bu, 0x00000003u, 0x0000000bu, 0x00000004u, 0x00030047u, 0x0000000bu, 0x00000002u, 0x00040047u, 0x00000023u, 0x0000000bu,
    0x0000002au, 0x00040047u, 0x00000031u, 0x0000001eu, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u,
    0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040015u, 0x00000008u, 0x00000020u,
    0x00000000u, 0x0004002bu, 0x00000008u, 0x00000009u, 0x00000001u, 0x0004001cu, 0x0000000au, 0x00000006u, 0x00000009u, 0x0006001eu,
    0x0000000bu, 0x00000007u, 0x00000006u, 0x0000000au, 0x0000000au, 0x00040020u, 0x0000000cu, 0x00000003u, 0x0000000bu, 0x0004003bu,
    0x0000000cu, 0x0000000du, 0x00000003u, 0x00040015u, 0x0000000eu, 0x00000020u, 0x00000001u, 0x0004002bu, 0x0000000eu, 0x0000000fu,
    0x00000000u, 0x00040017u, 0x00000010u, 0x00000006u, 0x00000002u, 0x0004002bu, 0x00000008u, 0x00000011u, 0x00000006u, 0x0004001cu,
    0x00000012u, 0x00000010u, 0x00000011u, 0x0004002bu, 0x00000006u, 0x00000013u, 0xbf666666u, 0x0004002bu, 0x00000006u, 0x00000014u,
    0xbf19999au, 0x0005002cu, 0x00000010u, 0x00000015u, 0x00000013u, 0x00000014u, 0x0004002bu, 0x00000006u, 0x00000016u, 0xbdcccccdu,
    0x0005002cu, 0x00000010u, 0x00000017u, 0x00000016u, 0x00000014u, 0x0004002bu, 0x00000006u, 0x00000018u, 0xbf000000u, 0x0004002bu,
    0x00000006u, 0x00000019u, 0x3f333333u, 0x0005002cu, 0x00000010u, 0x0000001au, 0x00000018u, 0x00000019u, 0x0004002bu, 0x00000006u,
    0x0000001bu, 0x3dcccccdu, 0x0005002cu, 0x00000010u, 0x0000001cu, 0x0000001bu, 0x00000014u, 0x0004002bu, 0x00000006u, 0x0000001du,
    0x3f666666u, 0x0005002cu, 0x00000010u, 0x0000001eu, 0x0000001du, 0x00000014u, 0x0004002bu, 0x00000006u, 0x0000001fu, 0x3f000000u,
    0x0005002cu, 0x00000010u, 0x00000020u, 0x0000001fu, 0x00000019u, 0x0009002cu, 0x00000012u, 0x00000021u, 0x00000015u, 0x00000017u,
    0x0000001au, 0x0000001cu, 0x0000001eu, 0x00000020u, 0x00040020u, 0x00000022u, 0x00000001u, 0x0000000eu, 0x0004003bu, 0x00000022u,
    0x00000023u, 0x00000001u, 0x00040020u, 0x00000025u, 0x00000007u, 0x00000012u, 0x00040020u, 0x00000027u, 0x00000007u, 0x00000010u,
    0x0004002bu, 0x00000006u, 0x0000002au, 0x00000000u, 0x0004002bu, 0x00000006u, 0x0000002bu, 0x3f800000u, 0x00040020u, 0x0000002fu,
    0x00000003u, 0x00000007u, 0x0004003bu, 0x0000002fu, 0x00000031u, 0x00000003u, 0x0004002bu, 0x0000000eu, 0x00000033u, 0x00000003u,
    0x00020014u, 0x00000034u, 0x0007002cu, 0x00000007u, 0x00000036u, 0x0000002bu, 0x0000002au, 0x0000002au, 0x0000002bu, 0x0007002cu,
    0x00000007u, 0x00000037u, 0x0000002au, 0x0000002bu, 0x0000002au, 0x0000002bu, 0x00040017u, 0x00000038u, 0x00000034u, 0x00000004u,
    0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003bu, 0x00000025u, 0x00000026u,
    0x00000007u, 0x0004003du, 0x0000000eu, 0x00000024u, 0x00000023u, 0x0003003eu, 0x00000026u, 0x00000021u, 0x00050041u, 0x00000027u,
    0x00000028u, 0x00000026u, 0x00000024u, 0x0004003du, 0x00000010u, 0x00000029u, 0x00000028u, 0x00050051u, 0x00000006u, 0x0000002cu,
    0x00000029u, 0x00000000u, 0x00050051u, 0x00000006u, 0x0000002du, 0x00000029u, 0x00000001u, 0x00070050u, 0x00000007u, 0x0000002eu,
    0x0000002cu, 0x0000002du, 0x0000002au, 0x0000002bu, 0x00050041u, 0x0000002fu, 0x00000030u, 0x0000000du, 0x0000000fu, 0x0003003eu,
    0x00000030u, 0x0000002eu, 0x000500b1u, 0x00000034u, 0x00000035u, 0x00000024u, 0x00000033u, 0x00070050u, 0x00000038u, 0x00000039u,
    0x00000035u, 0x00000035u, 0x00000035u, 0x00000035u, 0x000600a9u, 0x00000007u, 0x0000003au, 0x00000039u, 0x00000036u, 0x00000037u,
    0x0003003eu, 0x00000031u, 0x0000003au, 0x000100fdu, 0x00010038u,
};
static const uint32_t kIndFrag[] = {  // 312 bytes
    0x07230203u, 0x00010000u, 0x000d000au, 0x0000000du, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu, 0x00000001u, 0x4c534c47u,
    0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0007000fu, 0x00000004u, 0x00000004u, 0x6e69616du,
    0x00000000u, 0x00000009u, 0x0000000bu, 0x00030010u, 0x00000004u, 0x00000007u, 0x00040047u, 0x00000009u, 0x0000001eu, 0x00000000u,
    0x00040047u, 0x0000000bu, 0x0000001eu, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u,
    0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u,
    0x0004003bu, 0x00000008u, 0x00000009u, 0x00000003u, 0x00040020u, 0x0000000au, 0x00000001u, 0x00000007u, 0x0004003bu, 0x0000000au,
    0x0000000bu, 0x00000001u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003du,
    0x00000007u, 0x0000000cu, 0x0000000bu, 0x0003003eu, 0x00000009u, 0x0000000cu, 0x000100fdu, 0x00010038u,
};
static const uint32_t kSdpVert[] = {  // 1744 bytes
    0x07230203u, 0x00010000u, 0x000d000au, 0x00000056u, 0x00000000u, 0x00020011u, 0x00000001u, 0x00020011u, 0x0000114bu, 0x0009000au,
    0x5f565053u, 0x5f52484bu, 0x64616873u, 0x645f7265u, 0x5f776172u, 0x61726170u, 0x6574656du, 0x00007372u, 0x0006000bu, 0x00000001u,
    0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x000a000fu, 0x00000000u, 0x00000004u,
    0x6e69616du, 0x00000000u, 0x0000000au, 0x0000000cu, 0x00000012u, 0x00000020u, 0x00000045u, 0x00040047u, 0x0000000au, 0x0000000bu,
    0x0000002au, 0x00040047u, 0x0000000cu, 0x0000000bu, 0x00001148u, 0x00040047u, 0x00000012u, 0x0000000bu, 0x0000114au, 0x00050048u,
    0x0000001eu, 0x00000000u, 0x0000000bu, 0x00000000u, 0x00050048u, 0x0000001eu, 0x00000001u, 0x0000000bu, 0x00000001u, 0x00050048u,
    0x0000001eu, 0x00000002u, 0x0000000bu, 0x00000003u, 0x00050048u, 0x0000001eu, 0x00000003u, 0x0000000bu, 0x00000004u, 0x00030047u,
    0x0000001eu, 0x00000002u, 0x00040047u, 0x00000045u, 0x0000001eu, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u,
    0x00000002u, 0x00040015u, 0x00000006u, 0x00000020u, 0x00000001u, 0x00040020u, 0x00000009u, 0x00000001u, 0x00000006u, 0x0004003bu,
    0x00000009u, 0x0000000au, 0x00000001u, 0x0004003bu, 0x00000009u, 0x0000000cu, 0x00000001u, 0x00030016u, 0x0000000fu, 0x00000020u,
    0x0004003bu, 0x00000009u, 0x00000012u, 0x00000001u, 0x0004002bu, 0x00000006u, 0x00000014u, 0x00000000u, 0x00020014u, 0x00000015u,
    0x0004002bu, 0x0000000fu, 0x00000017u, 0xbf000000u, 0x0004002bu, 0x0000000fu, 0x00000018u, 0x3f000000u, 0x00040017u, 0x0000001au,
    0x0000000fu, 0x00000004u, 0x00040015u, 0x0000001bu, 0x00000020u, 0x00000000u, 0x0004002bu, 0x0000001bu, 0x0000001cu, 0x00000001u,
    0x0004001cu, 0x0000001du, 0x0000000fu, 0x0000001cu, 0x0006001eu, 0x0000001eu, 0x0000001au, 0x0000000fu, 0x0000001du, 0x0000001du,
    0x00040020u, 0x0000001fu, 0x00000003u, 0x0000001eu, 0x0004003bu, 0x0000001fu, 0x00000020u, 0x00000003u, 0x00040017u, 0x00000021u,
    0x0000000fu, 0x00000002u, 0x0004002bu, 0x0000001bu, 0x00000022u, 0x00000003u, 0x0004001cu, 0x00000023u, 0x00000021u, 0x00000022u,
    0x0004002bu, 0x0000000fu, 0x00000024u, 0xbecccccdu, 0x0004002bu, 0x0000000fu, 0x00000025u, 0xbf19999au, 0x0005002cu, 0x00000021u,
    0x00000026u, 0x00000024u, 0x00000025u, 0x0004002bu, 0x0000000fu, 0x00000027u, 0x3ecccccdu, 0x0005002cu, 0x00000021u, 0x00000028u,
    0x00000027u, 0x00000025u, 0x0004002bu, 0x0000000fu, 0x00000029u, 0x00000000u, 0x0004002bu, 0x0000000fu, 0x0000002au, 0x3f333333u,
    0x0005002cu, 0x00000021u, 0x0000002bu, 0x00000029u, 0x0000002au, 0x0006002cu, 0x00000023u, 0x0000002cu, 0x00000026u, 0x00000028u,
    0x0000002bu, 0x00040020u, 0x0000002eu, 0x00000007u, 0x00000023u, 0x00040020u, 0x00000030u, 0x00000007u, 0x00000021u, 0x0004002bu,
    0x0000000fu, 0x00000036u, 0x3f800000u, 0x00040020u, 0x0000003au, 0x00000003u, 0x0000001au, 0x0004003bu, 0x0000003au, 0x00000045u,
    0x00000003u, 0x0007002cu, 0x0000001au, 0x00000046u, 0x00000036u, 0x00000029u, 0x00000029u, 0x00000036u, 0x0004002bu, 0x00000006u,
    0x00000049u, 0x00000001u, 0x0004002bu, 0x00000006u, 0x0000004eu, 0x00000003u, 0x0007002cu, 0x0000001au, 0x00000053u, 0x00000029u,
    0x00000036u, 0x00000036u, 0x00000036u, 0x0007002cu, 0x0000001au, 0x00000055u, 0x00000036u, 0x00000036u, 0x00000029u, 0x00000036u,
    0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003bu, 0x0000002eu, 0x0000002fu,
    0x00000007u, 0x0004003du, 0x00000006u, 0x0000000bu, 0x0000000au, 0x0004003du, 0x00000006u, 0x0000000du, 0x0000000cu, 0x00050082u,
    0x00000006u, 0x0000000eu, 0x0000000bu, 0x0000000du, 0x0004003du, 0x00000006u, 0x00000013u, 0x00000012u, 0x000500aau, 0x00000015u,
    0x00000016u, 0x00000013u, 0x00000014u, 0x000600a9u, 0x0000000fu, 0x00000019u, 0x00000016u, 0x00000017u, 0x00000018u, 0x0003003eu,
    0x0000002fu, 0x0000002cu, 0x00050041u, 0x00000030u, 0x00000031u, 0x0000002fu, 0x0000000eu, 0x0004003du, 0x00000021u, 0x00000032u,
    0x00000031u, 0x00050050u, 0x00000021u, 0x00000034u, 0x00000019u, 0x00000029u, 0x00050081u, 0x00000021u, 0x00000035u, 0x00000032u,
    0x00000034u, 0x00050051u, 0x0000000fu, 0x00000037u, 0x00000035u, 0x00000000u, 0x00050051u, 0x0000000fu, 0x00000038u, 0x00000035u,
    0x00000001u, 0x00070050u, 0x0000001au, 0x00000039u, 0x00000037u, 0x00000038u, 0x00000029u, 0x00000036u, 0x00050041u, 0x0000003au,
    0x0000003bu, 0x00000020u, 0x00000014u, 0x0003003eu, 0x0000003bu, 0x00000039u, 0x000300f7u, 0x0000003fu, 0x00000000u, 0x000400fau,
    0x00000016u, 0x0000003eu, 0x0000003fu, 0x000200f8u, 0x0000003eu, 0x000500aau, 0x00000015u, 0x00000041u, 0x0000000du, 0x00000014u,
    0x000200f9u, 0x0000003fu, 0x000200f8u, 0x0000003fu, 0x000700f5u, 0x00000015u, 0x00000042u, 0x00000016u, 0x00000005u, 0x00000041u,
    0x0000003eu, 0x000300f7u, 0x00000044u, 0x00000000u, 0x000400fau, 0x00000042u, 0x00000043u, 0x00000047u, 0x000200f8u, 0x00000043u,
    0x0003003eu, 0x00000045u, 0x00000046u, 0x000200f9u, 0x00000044u, 0x000200f8u, 0x00000047u, 0x000500aau, 0x00000015u, 0x0000004au,
    0x00000013u, 0x00000049u, 0x000300f7u, 0x0000004cu, 0x00000000u, 0x000400fau, 0x0000004au, 0x0000004bu, 0x0000004cu, 0x000200f8u,
    0x0000004bu, 0x000500aau, 0x00000015u, 0x0000004fu, 0x0000000du, 0x0000004eu, 0x000200f9u, 0x0000004cu, 0x000200f8u, 0x0000004cu,
    0x000700f5u, 0x00000015u, 0x00000050u, 0x0000004au, 0x00000047u, 0x0000004fu, 0x0000004bu, 0x000300f7u, 0x00000052u, 0x00000000u,
    0x000400fau, 0x00000050u, 0x00000051u, 0x00000054u, 0x000200f8u, 0x00000051u, 0x0003003eu, 0x00000045u, 0x00000053u, 0x000200f9u,
    0x00000052u, 0x000200f8u, 0x00000054u, 0x0003003eu, 0x00000045u, 0x00000055u, 0x000200f9u, 0x00000052u, 0x000200f8u, 0x00000052u,
    0x000200f9u, 0x00000044u, 0x000200f8u, 0x00000044u, 0x000100fdu, 0x00010038u,
};

struct ExtensionProps { char name[256]; uint32_t spec; };
struct AppInfo { uint32_t sType; const void* pNext; const char* app; uint32_t app_ver; const char* eng; uint32_t eng_ver; uint32_t api_ver; };
struct InstInfo { uint32_t sType; const void* pNext; uint32_t flags; const AppInfo* app; uint32_t layer_n; const char* const* layers; uint32_t ext_n; const char* const* exts; };
struct QueueInfo { uint32_t sType; const void* pNext; uint32_t flags, family, count; const float* prio; };
struct Features { VkBool32 f[55]; };
using SdpFeatures = pntvk::abi::VkPhysicalDeviceShaderDrawParametersFeaturesAbi;
using DrawIndirectCmd = pntvk::abi::VkDrawIndirectCommandAbi;
using DrawIndexedIndirectCmd = pntvk::abi::VkDrawIndexedIndirectCommandAbi;
struct DevInfo {
    uint32_t sType; const void* pNext; uint32_t flags; uint32_t q_n; const QueueInfo* q;
    uint32_t layer_n; const char* const* layers; uint32_t ext_n; const char* const* exts; const Features* features;
};
struct BufferInfo { uint32_t type; const void* next; uint32_t flags; uint64_t size; uint32_t usage, sharing, families; const uint32_t* family; };
struct ImageInfo {
    uint32_t type; const void* next; uint32_t flags, kind, format, width, height, depth, mips, layers, samples, tiling, usage, sharing, families;
    const uint32_t* family; uint32_t layout;
};
struct ViewInfo { uint32_t type; const void* next; uint32_t flags; H image; uint32_t kind, format, map[4], aspect, mip, mips, layer, layers; };
struct MemoryInfo { uint32_t type; const void* next; uint64_t size; uint32_t index; };
struct Needs { uint64_t size, alignment; uint32_t types; };
struct MemoryTypes { uint32_t count; struct { uint32_t flags, heap; } type[32]; uint32_t heaps; struct { uint64_t size; uint32_t flags; } heap[16]; };
struct FenceInfo { uint32_t type; const void* next; uint32_t flags; };
struct PoolInfo { uint32_t type; const void* next; uint32_t flags, family; };
struct ShaderInfo { uint32_t type; const void* next; uint32_t flags; size_t size; const uint32_t* code; };
struct Attachment { uint32_t flags, format, samples, load, store, stencil_load, stencil_store, before, after; };
struct Reference { uint32_t attachment, layout; };
struct Subpass {
    uint32_t flags, point, inputs; const Reference* input; uint32_t colors; const Reference *color, *resolve, *depth; uint32_t keeps; const uint32_t* keep;
};
struct PassInfo {
    uint32_t type; const void* next; uint32_t flags, attachments; const Attachment* attachment; uint32_t subpasses; const Subpass* subpass;
    uint32_t dependencies; const void* dependency;
};
struct FrameInfo { uint32_t type; const void* next; uint32_t flags; H pass; uint32_t views; const H* view; uint32_t width, height, layers; };
struct LayoutInfo { uint32_t type; const void* next; uint32_t flags, sets; const H* set; uint32_t ranges; const void* range; };
struct Stage { uint32_t type; const void* next; uint32_t flags, stage; H module; const char* name; const void* special; };
struct VertexInput { uint32_t type; const void* next; uint32_t flags, bindings; const void* binding; uint32_t attributes; const void* attribute; };
struct Assembly { uint32_t type; const void* next; uint32_t flags, topology, restart; };
struct View { float x, y, width, height, near_depth, far_depth; };
struct Rect { int32_t x, y; uint32_t width, height; };
struct Views { uint32_t type; const void* next; uint32_t flags, views; const View* view; uint32_t scissors; const Rect* scissor; };
struct Raster {
    uint32_t type; const void* next; uint32_t flags, clamp, discard, mode, cull, front, bias; float bias_constant, bias_clamp, bias_slope, line;
};
struct Samples { uint32_t type; const void* next; uint32_t flags, count, shading; float least; const uint32_t* mask; uint32_t coverage, one; };
struct BlendOne { uint32_t on, factors[6], write; };
struct Blend { uint32_t type; const void* next; uint32_t flags, logic, op, count; const BlendOne* one; float constants[4]; };
struct PipelineInfo {
    uint32_t type; const void* next; uint32_t flags, stages; const Stage* stage; const VertexInput* vertex; const Assembly* assembly;
    const void* tessellation; const Views* views; const Raster* raster; const Samples* samples; const void* depth; const Blend* blend;
    const void* dynamic; H layout, pass; uint32_t subpass; H base; int32_t base_index;
};
struct CommandsInfo { uint32_t type; const void* next; H pool; uint32_t level, count; };
struct BeginInfo { uint32_t type; const void* next; uint32_t flags; const void* inherit; };
struct PassBegin { uint32_t type; const void* next; H pass, frame; Rect area; uint32_t clears; const float* clear; };
struct Submit {
    uint32_t type; const void* next; uint32_t waits; const H* wait; const uint32_t* stage; uint32_t commands; const Handle* command;
    uint32_t signals; const H* signal;
};
struct ImageBarrier {
    uint32_t type; const void* next;
    uint32_t src_access, dst_access, old_layout, new_layout, src_family, dst_family;
    H image;
    uint32_t aspect, mip, mips, layer, layers;
};
struct ImageCopy { uint64_t offset; uint32_t row, rows, aspect, mip, layer, layers; int32_t x, y, z; uint32_t width, height, depth; };

static Fn(WINAPI* g_proc)(Handle, const char*);
static bool g_failed = false;

template <typename... A>
static int call_rc(const char* name, A... args) {
    auto f = reinterpret_cast<int(WINAPI*)(A...)>(g_proc(nullptr, name));
    if (!f) {
        std::printf("no %s\n", name);
        g_failed = true;
        return -100;
    }
    return f(args...);
}

template <typename... A>
static bool call_void(const char* name, A... args) {
    auto f = reinterpret_cast<void(WINAPI*)(A...)>(g_proc(nullptr, name));
    if (!f) {
        std::printf("no %s\n", name);
        g_failed = true;
        return false;
    }
    f(args...);
    return true;
}

static void check(const char* label, bool ok) {
    if (!ok) g_failed = true;
    std::printf("%s: %d\n", label, ok ? 1 : 0);
}

static bool has_ext(const ExtensionProps* list, uint32_t n, const char* name) {
    for (uint32_t i = 0; i < n; ++i) {
        if (std::strcmp(list[i].name, name) == 0) return true;
    }
    return false;
}

static bool px_eq(const uint8_t* rgba, uint8_t r, uint8_t g, uint8_t b) {
    return rgba[0] == r && rgba[1] == g && rgba[2] == b && rgba[3] == 255;
}

struct RenderCtx {
    Handle dev = nullptr;
    Handle queue = nullptr;
    MemoryTypes mem_types{};
    H image = 0, img_mem = 0, view = 0, pass = 0, frame = 0, layout = 0;
    H vsh = 0, fsh = 0, pipeline = 0;
    H pool = 0, fence = 0;
    Handle cmd = nullptr;
    H read_buf = 0, read_mem = 0;
    uint8_t* read_ptr = nullptr;

    H alloc_mem(const Needs& needs, uint32_t flags) {
        H m = 0;
        for (uint32_t i = 0; i < mem_types.count; ++i) {
            if (((needs.types >> i) & 1u) && (mem_types.type[i].flags & flags) == flags) {
                MemoryInfo mi{5, nullptr, needs.size, i};
                if (call_rc("vkAllocateMemory", dev, &mi, nullptr, &m) == 0) return m;
            }
        }
        return 0;
    }

    bool make_buf(uint64_t size, uint32_t usage, H& out_buf, H& out_mem) {
        BufferInfo bi{12, nullptr, 0, size, usage, 0, 0, nullptr};
        if (call_rc("vkCreateBuffer", dev, &bi, nullptr, &out_buf) != 0 || !out_buf) return false;
        Needs n{};
        if (!call_void("vkGetBufferMemoryRequirements", dev, out_buf, &n)) return false;
        out_mem = alloc_mem(n, 2u | 4u);  // HOST_VISIBLE | HOST_COHERENT
        if (!out_mem) return false;
        return call_rc("vkBindBufferMemory", dev, out_buf, out_mem, uint64_t{0}) == 0;
    }

    bool upload(H mem, const void* data, uint64_t bytes) {
        void* p = nullptr;
        if (call_rc("vkMapMemory", dev, mem, uint64_t{0}, bytes, 0u, &p) != 0 || !p) return false;
        std::memcpy(p, data, static_cast<size_t>(bytes));
        return call_void("vkUnmapMemory", dev, mem);
    }

    bool init(Handle pd, bool enable_mdi, bool enable_sdp, const uint32_t* vert_spv, size_t vert_bytes) {
        const float prio = 1.0f;
        QueueInfo qi{2, nullptr, 0, 0, 1, &prio};
        Features feat{};
        feat.f[9] = enable_mdi ? 1u : 0u;
        SdpFeatures sdp{pntvk::abi::kSTypeShaderDrawParametersFeatures, nullptr, enable_sdp ? 1u : 0u};
        const char* sdp_ext = "VK_KHR_shader_draw_parameters";
        DevInfo di{3, enable_sdp ? &sdp : nullptr, 0, 1, &qi, 0, nullptr, enable_sdp ? 1u : 0u, enable_sdp ? &sdp_ext : nullptr, &feat};
        if (call_rc("vkCreateDevice", pd, &di, nullptr, &dev) != 0 || !dev) return false;
        call_void("vkGetDeviceQueue", dev, 0u, 0u, &queue);
        call_void("vkGetPhysicalDeviceMemoryProperties", pd, &mem_types);
        if (!queue) return false;

        ImageInfo ii{14, nullptr, 0, 1, kFmtRgba, kSize, kSize, 1, 1, 1, 1, 0, 0x10u | kUsageTransferSrc, 0, 0, nullptr, 0};
        if (call_rc("vkCreateImage", dev, &ii, nullptr, &image) != 0) return false;
        Needs n{};
        call_void("vkGetImageMemoryRequirements", dev, image, &n);
        img_mem = alloc_mem(n, 1u);
        if (!img_mem) img_mem = alloc_mem(n, 0u);
        if (!img_mem || call_rc("vkBindImageMemory", dev, image, img_mem, uint64_t{0}) != 0) return false;

        ViewInfo vi{15, nullptr, 0, image, 1, kFmtRgba, {}, 1, 0, 1, 0, 1};
        if (call_rc("vkCreateImageView", dev, &vi, nullptr, &view) != 0) return false;

        Attachment att{0, kFmtRgba, 1, 1, 0, 2, 1, 0, 2};  // CLEAR -> COLOR_ATTACHMENT_OPTIMAL
        Reference ref{0, 2};
        Subpass sub{0, 0, 0, nullptr, 1, &ref, nullptr, nullptr, 0, nullptr};
        PassInfo rpi{38, nullptr, 0, 1, &att, 1, &sub, 0, nullptr};
        if (call_rc("vkCreateRenderPass", dev, &rpi, nullptr, &pass) != 0) return false;

        FrameInfo fi{37, nullptr, 0, pass, 1, &view, kSize, kSize, 1};
        if (call_rc("vkCreateFramebuffer", dev, &fi, nullptr, &frame) != 0) return false;

        LayoutInfo li{30, nullptr, 0, 0, nullptr, 0, nullptr};
        if (call_rc("vkCreatePipelineLayout", dev, &li, nullptr, &layout) != 0) return false;

        ShaderInfo vsi{16, nullptr, 0, vert_bytes, vert_spv};
        ShaderInfo fsi{16, nullptr, 0, sizeof(kIndFrag), kIndFrag};
        if (call_rc("vkCreateShaderModule", dev, &vsi, nullptr, &vsh) != 0) return false;
        if (call_rc("vkCreateShaderModule", dev, &fsi, nullptr, &fsh) != 0) return false;

        Stage stages[2] = {{18, nullptr, 0, 0x01u, vsh, "main", nullptr}, {18, nullptr, 0, 0x10u, fsh, "main", nullptr}};
        VertexInput vin{19, nullptr, 0, 0, nullptr, 0, nullptr};
        Assembly asm_i{20, nullptr, 0, 3, 0};  // TRIANGLE_LIST
        View vp{0, 0, static_cast<float>(kSize), static_cast<float>(kSize), 0, 1};
        Rect sc{0, 0, kSize, kSize};
        Views vs{22, nullptr, 0, 1, &vp, 1, &sc};
        Raster rs{23, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};  // CULL_MODE_NONE
        Samples sm{24, nullptr, 0, 1, 0, 0, nullptr, 0, 0};
        BlendOne bo{0, {}, 15};
        Blend bl{26, nullptr, 0, 0, 0, 1, &bo, {}};
        PipelineInfo pi{28, nullptr, 0, 2, stages, &vin, &asm_i, nullptr, &vs, &rs, &sm, nullptr, &bl, nullptr, layout, pass, 0, 0, -1};
        if (call_rc("vkCreateGraphicsPipelines", dev, H{0}, 1u, &pi, nullptr, &pipeline) != 0) return false;

        PoolInfo pool_i{39, nullptr, 2, 0};
        if (call_rc("vkCreateCommandPool", dev, &pool_i, nullptr, &pool) != 0) return false;
        CommandsInfo ci{40, nullptr, pool, 0, 1};
        if (call_rc("vkAllocateCommandBuffers", dev, &ci, &cmd) != 0 || !cmd) return false;
        FenceInfo fi_s{8, nullptr, 0};
        if (call_rc("vkCreateFence", dev, &fi_s, nullptr, &fence) != 0) return false;

        if (!make_buf(kSize * kSize * 4, kUsageTransferDst, read_buf, read_mem)) return false;
        return true;
    }

    template <typename F>
    bool render_and_read(F draw_fn) {
        BeginInfo bi{42, nullptr, 1, nullptr};
        if (call_rc("vkBeginCommandBuffer", cmd, &bi) != 0) return false;
        const float blue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        PassBegin pb{43, nullptr, pass, frame, {0, 0, kSize, kSize}, 1, blue};
        call_void("vkCmdBeginRenderPass", cmd, &pb, 0u);
        call_void("vkCmdBindPipeline", cmd, 0u, pipeline);
        draw_fn();
        call_void("vkCmdEndRenderPass", cmd);
        // Order color writes before transfer reads and perform the layout transition explicitly.
        ImageBarrier barrier{45, nullptr, 0x100, 0x800, 2, 6, ~0u, ~0u, image, 1, 0, 1, 0, 1};
        call_void("vkCmdPipelineBarrier", cmd, 0x400u, 0x1000u, 0u, 0u, nullptr, 0u, nullptr, 1u, &barrier);
        ImageCopy copy{0, 0, 0, 1, 0, 0, 1, 0, 0, 0, kSize, kSize, 1};
        call_void("vkCmdCopyImageToBuffer", cmd, image, 6u, read_buf, 1u, &copy);
        if (call_rc("vkEndCommandBuffer", cmd) != 0) return false;
        Submit sub{4, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
        if (call_rc("vkQueueSubmit", queue, 1u, &sub, fence) != 0) return false;
        if (call_rc("vkWaitForFences", dev, 1u, &fence, 1u, uint64_t{5000000000}) != 0) return false;
        if (call_rc("vkResetFences", dev, 1u, &fence) != 0) return false;
        void* p = nullptr;
        if (call_rc("vkMapMemory", dev, read_mem, uint64_t{0}, uint64_t{kSize * kSize * 4}, 0u, &p) != 0 || !p) return false;
        read_ptr = static_cast<uint8_t*>(p);
        return true;
    }

    const uint8_t* px(uint32_t x, uint32_t y) const { return read_ptr + (y * kSize + x) * 4; }
    void unmap() {
        if (read_ptr) {
            call_void("vkUnmapMemory", dev, read_mem);
            read_ptr = nullptr;
        }
    }

    bool all_blue() const {
        return px_eq(px(16, 20), 0, 0, 255) && px_eq(px(48, 20), 0, 0, 255) &&
               px_eq(px(32, 32), 0, 0, 255) && px_eq(px(2, 2), 0, 0, 255);
    }

    void dump_px(const char* tag) const {
        if (!read_ptr) return;
        const uint8_t* l = px(16, 20);
        const uint8_t* r = px(48, 20);
        const uint8_t* m = px(32, 32);
        std::printf("  %s px L=(%u,%u,%u,%u) R=(%u,%u,%u,%u) M=(%u,%u,%u,%u)\n",
                    tag, l[0], l[1], l[2], l[3], r[0], r[1], r[2], r[3], m[0], m[1], m[2], m[3]);
    }

    void destroy_buf(H b, H m) {
        if (b) call_void("vkDestroyBuffer", dev, b, nullptr);
        if (m) call_void("vkFreeMemory", dev, m, nullptr);
    }

    void cleanup() {
        if (!dev) return;
        unmap();
        call_rc("vkDeviceWaitIdle", dev);
        destroy_buf(read_buf, read_mem);
        if (fence) call_void("vkDestroyFence", dev, fence, nullptr);
        if (pool) call_void("vkDestroyCommandPool", dev, pool, nullptr);
        if (pipeline) call_void("vkDestroyPipeline", dev, pipeline, nullptr);
        if (fsh) call_void("vkDestroyShaderModule", dev, fsh, nullptr);
        if (vsh) call_void("vkDestroyShaderModule", dev, vsh, nullptr);
        if (layout) call_void("vkDestroyPipelineLayout", dev, layout, nullptr);
        if (frame) call_void("vkDestroyFramebuffer", dev, frame, nullptr);
        if (pass) call_void("vkDestroyRenderPass", dev, pass, nullptr);
        if (view) call_void("vkDestroyImageView", dev, view, nullptr);
        if (image) call_void("vkDestroyImage", dev, image, nullptr);
        if (img_mem) call_void("vkFreeMemory", dev, img_mem, nullptr);
        call_void("vkDestroyDevice", dev, nullptr);
        dev = nullptr;
    }
};

int main() {
#ifdef __x86_64__
    HMODULE icd = LoadLibraryW(L"pntvk64.dll");
#else
    HMODULE icd = LoadLibraryW(L"pntvk.dll");
#endif
    if (!icd) return std::puts("no pntvk.dll"), 1;
    {
        auto* base = reinterpret_cast<const uint8_t*>(icd);
        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        uint16_t machine = 0;
        if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
            auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            if (nt->Signature == IMAGE_NT_SIGNATURE) machine = nt->FileHeader.Machine;
        }
#if defined(_M_ARM64) || defined(__aarch64__)
        constexpr uint16_t kWantMachine = IMAGE_FILE_MACHINE_ARM64;
#elif defined(_M_X64) || defined(__x86_64__)
        constexpr uint16_t kWantMachine = IMAGE_FILE_MACHINE_AMD64;
#else
        constexpr uint16_t kWantMachine = IMAGE_FILE_MACHINE_I386;
#endif
        if (machine != kWantMachine) {
            wchar_t path[MAX_PATH]{};
            GetModuleFileNameW(icd, path, MAX_PATH);
            std::printf("wrong pntvk arch: got=0x%04x want=0x%04x path='%ls'\n", machine, kWantMachine, path);
            return 1;
        }
    }
    g_proc = reinterpret_cast<decltype(g_proc)>(reinterpret_cast<void*>(GetProcAddress(icd, "vk_icdGetInstanceProcAddr")));
    if (!g_proc) return std::puts("no vk_icdGetInstanceProcAddr"), 1;

    const char* iexts[] = {"VK_KHR_surface", "VK_KHR_win32_surface", "VK_KHR_get_physical_device_properties2"};
    AppInfo app{0, nullptr, "vk_indirect", 1, "pntvk_test", 1, (1u << 22)};
    InstInfo ici{1, nullptr, 0, &app, 0, nullptr, 3, iexts};
    Handle inst = nullptr;
    if (call_rc("vkCreateInstance", &ici, nullptr, &inst) != 0 || !inst) {
        std::puts("create instance fail");
        return 2;
    }
    Handle gpus[8]{};
    uint32_t gpu_n = 8;
    if (call_rc("vkEnumeratePhysicalDevices", inst, &gpu_n, gpus) != 0 || !gpu_n) {
        call_void("vkDestroyInstance", inst, nullptr);
        std::puts("enum physical devices fail");
        return 3;
    }
    Handle pd = gpus[0];

    Features feats{};
    call_void("vkGetPhysicalDeviceFeatures", pd, &feats);
    const bool has_mdi = feats.f[9] != 0;

    uint32_t de_n = 0;
    ExtensionProps dev_exts[16]{};
    call_rc("vkEnumerateDeviceExtensionProperties", pd, nullptr, &de_n, nullptr);
    if (de_n > 16) de_n = 16;
    call_rc("vkEnumerateDeviceExtensionProperties", pd, nullptr, &de_n, dev_exts);
    const bool has_sdp = has_ext(dev_exts, de_n, "VK_KHR_shader_draw_parameters");

    // Pass 1 & 2 & negative guards on device with multiDrawIndirect enabled
    RenderCtx ctx;
    if (!ctx.init(pd, has_mdi, false, kIndVert, sizeof(kIndVert))) {
        std::puts("ctx init fail");
        ctx.cleanup();
        call_void("vkDestroyInstance", inst, nullptr);
        return 4;
    }

    // Build indirect draw buffer (stride=24, 2 commands = 48 bytes in 64-byte buffer)
    uint8_t ind_bytes[64]{};
    DrawIndirectCmd c0{3, 1, 0, 0};
    DrawIndirectCmd c1{3, 1, 3, 0};
    std::memcpy(ind_bytes + 0, &c0, sizeof(c0));
    std::memcpy(ind_bytes + 24, &c1, sizeof(c1));
    H ind_buf = 0, ind_mem = 0;
    ctx.make_buf(64, kUsageIndirectBuf, ind_buf, ind_mem);
    ctx.upload(ind_mem, ind_bytes, sizeof(ind_bytes));

    // 1. vkCmdDrawIndirect (multiDrawIndirect, non-tight stride 24)
    bool ok1 = false;
    if (has_mdi && ctx.render_and_read([&] { call_void("vkCmdDrawIndirect", ctx.cmd, ind_buf, uint64_t{0}, 2u, 24u); })) {
        ok1 = px_eq(ctx.px(16, 20), 255, 0, 0) && px_eq(ctx.px(48, 20), 0, 255, 0) &&
              px_eq(ctx.px(32, 32), 0, 0, 255) && px_eq(ctx.px(2, 2), 0, 0, 255);
        if (!ok1) ctx.dump_px("draw_ind");
        ctx.unmap();
    }
    check("draw indirect multi", ok1);

    // 2. vkCmdDrawIndexedIndirect (uint16 index buffer, firstIndex=3, vertexOffset=3, stride=28)
    uint16_t indices[6] = {0, 1, 2, 0, 1, 2};
    H idx_buf = 0, idx_mem = 0;
    ctx.make_buf(64, kUsageIndexBuf, idx_buf, idx_mem);
    ctx.upload(idx_mem, indices, sizeof(indices));

    uint8_t iind_bytes[64]{};
    DrawIndexedIndirectCmd ic0{3, 1, 0, 0, 0};
    DrawIndexedIndirectCmd ic1{3, 1, 3, 3, 0};
    std::memcpy(iind_bytes + 0, &ic0, sizeof(ic0));
    std::memcpy(iind_bytes + 28, &ic1, sizeof(ic1));
    H iind_buf = 0, iind_mem = 0;
    ctx.make_buf(64, kUsageIndirectBuf, iind_buf, iind_mem);
    ctx.upload(iind_mem, iind_bytes, sizeof(iind_bytes));

    bool ok2 = false;
    if (has_mdi && ctx.render_and_read([&] {
            call_void("vkCmdBindIndexBuffer", ctx.cmd, idx_buf, uint64_t{0}, 0u);  // UINT16
            call_void("vkCmdDrawIndexedIndirect", ctx.cmd, iind_buf, uint64_t{0}, 2u, 28u);
        })) {
        ok2 = px_eq(ctx.px(16, 20), 255, 0, 0) && px_eq(ctx.px(48, 20), 0, 255, 0) &&
              px_eq(ctx.px(32, 32), 0, 0, 255) && px_eq(ctx.px(2, 2), 0, 0, 255);
        if (!ok2) ctx.dump_px("draw_idx_ind");
        ctx.unmap();
    }
    check("draw indexed indirect multi", ok2);

    // 3. Negative: buffer missing VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT must be rejected (stays blue)
    H bad_usage_buf = 0, bad_usage_mem = 0;
    ctx.make_buf(64, kUsageTransferDst, bad_usage_buf, bad_usage_mem);
    ctx.upload(bad_usage_mem, ind_bytes, sizeof(ind_bytes));
    bool neg1 = false;
    if (ctx.render_and_read([&] { call_void("vkCmdDrawIndirect", ctx.cmd, bad_usage_buf, uint64_t{0}, 1u, 16u); })) {
        neg1 = ctx.all_blue();
        if (!neg1) ctx.dump_px("neg_usage");
        ctx.unmap();
    }
    check("neg no indirect usage", neg1);

    // 4. Negative: unaligned offset (2) must be rejected (stays blue)
    bool neg2 = false;
    if (ctx.render_and_read([&] { call_void("vkCmdDrawIndirect", ctx.cmd, ind_buf, uint64_t{2}, 1u, 16u); })) {
        neg2 = ctx.all_blue();
        if (!neg2) ctx.dump_px("neg_align");
        ctx.unmap();
    }
    check("neg unaligned offset", neg2);

    // 5. Negative: out-of-bounds buffer (32B cannot hold 2 draws at stride 24 = needs 40B)
    H small_buf = 0, small_mem = 0;
    ctx.make_buf(32, kUsageIndirectBuf, small_buf, small_mem);
    ctx.upload(small_mem, ind_bytes, 32);
    bool neg3 = false;
    if (ctx.render_and_read([&] { call_void("vkCmdDrawIndirect", ctx.cmd, small_buf, uint64_t{0}, 2u, 24u); })) {
        neg3 = ctx.all_blue();
        if (!neg3) ctx.dump_px("neg_oob");
        ctx.unmap();
    }
    check("neg oob buffer", neg3);

    ctx.destroy_buf(small_buf, small_mem);
    ctx.destroy_buf(bad_usage_buf, bad_usage_mem);
    ctx.destroy_buf(iind_buf, iind_mem);
    ctx.destroy_buf(idx_buf, idx_mem);
    ctx.destroy_buf(ind_buf, ind_mem);
    ctx.cleanup();

    // Pass 3: Device WITHOUT multiDrawIndirect (drawCount=2 rejected, drawCount=1 stride=0 allowed)
    RenderCtx ctx_nomdi;
    if (!ctx_nomdi.init(pd, false, false, kIndVert, sizeof(kIndVert))) {
        std::puts("ctx_nomdi init fail");
        ctx_nomdi.cleanup();
        call_void("vkDestroyInstance", inst, nullptr);
        return 5;
    }
    H n_buf = 0, n_mem = 0;
    ctx_nomdi.make_buf(64, kUsageIndirectBuf, n_buf, n_mem);
    ctx_nomdi.upload(n_mem, ind_bytes, sizeof(ind_bytes));

    bool neg_feat = false;
    if (ctx_nomdi.render_and_read([&] { call_void("vkCmdDrawIndirect", ctx_nomdi.cmd, n_buf, uint64_t{0}, 2u, 24u); })) {
        neg_feat = ctx_nomdi.all_blue();
        if (!neg_feat) ctx_nomdi.dump_px("neg_feat");
        ctx_nomdi.unmap();
    }
    check("neg no feature multi", neg_feat);

    bool pos_single = false;
    if (ctx_nomdi.render_and_read([&] { call_void("vkCmdDrawIndirect", ctx_nomdi.cmd, n_buf, uint64_t{0}, 1u, 0u); })) {
        pos_single = px_eq(ctx_nomdi.px(16, 20), 255, 0, 0) && px_eq(ctx_nomdi.px(48, 20), 0, 0, 255) &&
                     px_eq(ctx_nomdi.px(2, 2), 0, 0, 255);
        if (!pos_single) ctx_nomdi.dump_px("pos_single");
        ctx_nomdi.unmap();
    }
    check("pos no feature single", pos_single);

    ctx_nomdi.destroy_buf(n_buf, n_mem);
    ctx_nomdi.cleanup();

    // Pass 4: Conditional shaderDrawParameters rendering test (DrawIndex + BaseVertex)
    if (has_sdp && has_mdi) {
        RenderCtx ctx_sdp;
        if (!ctx_sdp.init(pd, true, true, kSdpVert, sizeof(kSdpVert))) {
            std::puts("ctx_sdp init fail");
            ctx_sdp.cleanup();
            check("sdp draw verified", false);
        } else {
            H s_buf = 0, s_mem = 0;
            ctx_sdp.make_buf(64, kUsageIndirectBuf, s_buf, s_mem);
            ctx_sdp.upload(s_mem, ind_bytes, sizeof(ind_bytes));
            bool ok_sdp = false;
            if (ctx_sdp.render_and_read([&] { call_void("vkCmdDrawIndirect", ctx_sdp.cmd, s_buf, uint64_t{0}, 2u, 24u); })) {
                ok_sdp = px_eq(ctx_sdp.px(16, 20), 255, 0, 0) && px_eq(ctx_sdp.px(48, 20), 0, 255, 255) &&
                         px_eq(ctx_sdp.px(32, 32), 0, 0, 255) && px_eq(ctx_sdp.px(2, 2), 0, 0, 255);
                if (!ok_sdp) ctx_sdp.dump_px("sdp");
                ctx_sdp.unmap();
            }
            check("sdp draw verified", ok_sdp);
            ctx_sdp.destroy_buf(s_buf, s_mem);
            ctx_sdp.cleanup();
        }
    } else {
        std::puts("sdp draw skipped (unsupported on host)");
    }

    call_void("vkDestroyInstance", inst, nullptr);
    if (g_failed) return std::puts("fail"), 1;
    std::puts("done");
    return 0;
}
