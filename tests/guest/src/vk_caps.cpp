// Phase 1C Vulkan compatibility test for pntvk.dll: positive and negative tests for
// API version honesty, instance/device extension enumeration and validation, layers,
// physical device *2 queries, real format/image-format properties, feature negotiation
// (including unsupported core & pNext features), queue family checks, Win32 surface,
// and swapchain creation validation. Returns non-zero if any check fails.
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../../../driver/vulkan/vk_features_abi.hpp"
#include "../../../driver/vulkan/vk_limits_abi.hpp"

using Handle = void*;
using H = uint64_t;
using VkResult = int32_t;
using VkBool32 = uint32_t;
using Fn = void (*)();

constexpr VkResult VK_SUCCESS = 0;
constexpr VkResult VK_ERROR_INITIALIZATION_FAILED = -3;
constexpr VkResult VK_ERROR_LAYER_NOT_PRESENT = -6;
constexpr VkResult VK_ERROR_EXTENSION_NOT_PRESENT = -7;
constexpr VkResult VK_ERROR_FEATURE_NOT_PRESENT = -8;
constexpr VkResult VK_ERROR_INCOMPATIBLE_DRIVER = -9;
constexpr VkResult VK_ERROR_FORMAT_NOT_SUPPORTED = -11;

struct ExtensionProps { char name[256]; uint32_t spec; };
struct AppInfo { uint32_t sType; const void* pNext; const char* app; uint32_t app_ver; const char* eng; uint32_t eng_ver; uint32_t api_ver; };
struct InstInfo { uint32_t sType; const void* pNext; uint32_t flags; const AppInfo* app; uint32_t layer_n; const char* const* layers; uint32_t ext_n; const char* const* exts; };
struct QueueInfo { uint32_t sType; const void* pNext; uint32_t flags, family, count; const float* prio; };
struct Features { VkBool32 f[55]; };
struct Features2 { uint32_t sType; void* pNext; Features features; };
using Vk11Features = pntvk::abi::VkPhysicalDeviceVulkan11FeaturesAbi;
using Vk12Features = pntvk::abi::VkPhysicalDeviceVulkan12FeaturesAbi;
using Vk13Features = pntvk::abi::VkPhysicalDeviceVulkan13FeaturesAbi;
using SdpFeatures = pntvk::abi::VkPhysicalDeviceShaderDrawParametersFeaturesAbi;
using Robustness2Features = pntvk::abi::VkPhysicalDeviceRobustness2FeaturesExtAbi;
struct UnknownPNext { uint32_t sType; void* pNext; uint32_t sentinel[2]; };
struct DevInfo {
    uint32_t sType; const void* pNext; uint32_t flags; uint32_t q_n; const QueueInfo* q;
    uint32_t layer_n; const char* const* layers; uint32_t ext_n; const char* const* exts; const Features* features;
};
// Exact Khronos Vulkan 1.0 layouts shared with icd_dll.cpp (verified against vulkan_core.h):
// - _WIN64 (ARM64 / x64): Limits=504B, Props=824B (align 8), Props2=840B
// - x86-32 (pntvk32):     Limits=496B, Props=816B (align 8), Props2=824B
using Limits = pntvk::abi::VkPhysicalDeviceLimitsLayout<size_t>;
using SparseProps = pntvk::abi::VkPhysicalDeviceSparsePropertiesLayout;
using Props = pntvk::abi::VkPhysicalDevicePropertiesLayout<size_t>;
struct Props2 { uint32_t sType; void* pNext; Props props; };
struct FormatProps { uint32_t linear, optimal, buffer; };
struct FormatProps2 { uint32_t sType; void* pNext; FormatProps props; };
struct ImageFormatProps { uint32_t w, h, d, mips, layers, samples; uint64_t max_bytes; };
struct ImageFormatInfo2 { uint32_t sType; const void* pNext; uint32_t fmt, type, tiling, usage, flags; };
struct ImageFormatProps2 { uint32_t sType; void* pNext; ImageFormatProps props; };
struct MemProps { uint32_t type_n; struct { uint32_t flags, heap; } types[32]; uint32_t heap_n; struct { uint64_t size; uint32_t flags, pad; } heaps[16]; };
struct MemProps2 { uint32_t sType; void* pNext; MemProps mem; };
struct QfProps { uint32_t flags, count, ts_bits, gx, gy, gz; };
struct QfProps2 { uint32_t sType; void* pNext; QfProps qf; };
struct Win32SurfaceInfo { uint32_t type; const void* next; uint32_t flags; HINSTANCE inst; HWND hwnd; };
struct SurfaceInfo2 { uint32_t sType; const void* pNext; H surface; };
struct Extent2D { uint32_t width, height; };
struct SurfaceCaps { uint32_t min_c, max_c; Extent2D cur, min_e, max_e; uint32_t layers, trans, cur_trans, alpha, usage; };
struct SurfaceCaps2 { uint32_t sType; void* pNext; SurfaceCaps caps; };
struct SurfaceFormat { uint32_t format, space; };
struct SurfaceFormat2 { uint32_t sType; void* pNext; SurfaceFormat fmt; };
struct SwapchainInfo {
    uint32_t type; const void* next; uint32_t flags; H surface; uint32_t min_images, format, color_space;
    Extent2D extent; uint32_t layers, usage, sharing, families; const uint32_t* family;
    uint32_t pre_transform, alpha, present_mode, clipped; H old_swapchain;
};

// Cross-ABI verification against official Khronos vulkan_core.h layout.
static_assert(alignof(Limits) == 8);
static_assert(alignof(Props) == 8);
static_assert(offsetof(Props, deviceName) == 20);
static_assert(offsetof(Props, pipelineCacheUUID) == 276);
static_assert(offsetof(Props, limits) == 296);
static_assert(sizeof(SparseProps) == 20);
static_assert(sizeof(Features) == 220);
static_assert(sizeof(FormatProps) == 12);
static_assert(sizeof(ImageFormatProps) == 32 && alignof(ImageFormatProps) == 8);
static_assert(sizeof(MemProps) == 520 && alignof(MemProps) == 8);
static_assert(sizeof(QfProps) == 24);
static_assert(sizeof(SurfaceCaps) == 52);
static_assert(sizeof(SurfaceFormat) == 8);
#if defined(_WIN64)
static_assert(sizeof(Limits) == 504);
static_assert(offsetof(Limits, minMemoryMapAlignment) == 304);
static_assert(offsetof(Limits, minTexelBufferOffsetAlignment) == 312);
static_assert(offsetof(Limits, minUniformBufferOffsetAlignment) == 320);
static_assert(offsetof(Limits, minStorageBufferOffsetAlignment) == 328);
static_assert(offsetof(Limits, optimalBufferCopyOffsetAlignment) == 480);
static_assert(offsetof(Limits, nonCoherentAtomSize) == 496);
static_assert(offsetof(Props, sparseProperties) == 800);
static_assert(sizeof(Props) == 824);
static_assert(offsetof(Props2, props) == 16);
static_assert(sizeof(Props2) == 840);
static_assert(sizeof(SurfaceInfo2) == 24);
#else
static_assert(sizeof(Limits) == 496);
static_assert(offsetof(Limits, minMemoryMapAlignment) == 300);
static_assert(offsetof(Limits, minTexelBufferOffsetAlignment) == 304);
static_assert(offsetof(Limits, minUniformBufferOffsetAlignment) == 312);
static_assert(offsetof(Limits, minStorageBufferOffsetAlignment) == 320);
static_assert(offsetof(Limits, optimalBufferCopyOffsetAlignment) == 472);
static_assert(offsetof(Limits, nonCoherentAtomSize) == 488);
static_assert(offsetof(Props, sparseProperties) == 792);
static_assert(sizeof(Props) == 816);
static_assert(offsetof(Props2, props) == 8);
static_assert(sizeof(Props2) == 824);
static_assert(sizeof(SurfaceInfo2) == 16);
#endif

template <typename T>
struct alignas(16) Guarded {
    static constexpr size_t kGuardBytes = 64;
    static constexpr uint8_t kCanary = 0xA5u;
    uint8_t pre[kGuardBytes];
    T val;
    uint8_t post[kGuardBytes];

    Guarded() : val{} {
        std::memset(pre, kCanary, sizeof(pre));
        std::memset(post, kCanary, sizeof(post));
    }
    int first_bad(const uint8_t* buf, size_t n) const {
        for (size_t i = 0; i < n; ++i) {
            if (buf[i] != kCanary) return static_cast<int>(i);
        }
        return -1;
    }
    int bad_pre() const { return first_bad(pre, sizeof(pre)); }
    int bad_post() const { return first_bad(post, sizeof(post)); }
    bool ok() const { return bad_pre() < 0 && bad_post() < 0; }
};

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
static uint32_t call_u32(const char* name, A... args) {
    auto f = reinterpret_cast<uint32_t(WINAPI*)(A...)>(g_proc(nullptr, name));
    if (!f) {
        std::printf("no %s\n", name);
        g_failed = true;
        return 0;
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

int main() {
#ifdef __x86_64__
    HMODULE icd = LoadLibraryW(L"pntvk64.dll");
#else
    HMODULE icd = LoadLibraryW(L"pntvk.dll");
#endif
    if (!icd) return std::puts("no pntvk.dll"), 1;
    // Verify the loaded ICD DLL actually matches this test executable's architecture
    // (x64 -> System32\pntvk64.dll, ARM64 -> System32\pntvk.dll, x86 -> SysWOW64\pntvk.dll).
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

    // 1. Instance version & layer/extension enumeration
    uint32_t inst_ver = 0;
    const VkResult vr_ver = call_rc("vkEnumerateInstanceVersion", &inst_ver);
    check("inst ver 1.0 honest", vr_ver == VK_SUCCESS && (inst_ver >> 22) == 1u && ((inst_ver >> 12) & 0x3FFu) == 0u);

    uint32_t layer_n = 99;
    check("inst layers empty", call_rc("vkEnumerateInstanceLayerProperties", &layer_n, nullptr) == VK_SUCCESS && layer_n == 0);

    uint32_t ie_n = 0;
    ExtensionProps inst_exts[16]{};
    const bool ie_ok = call_rc("vkEnumerateInstanceExtensionProperties", nullptr, &ie_n, nullptr) == VK_SUCCESS &&
                       ie_n > 0 && ie_n <= 16 &&
                       call_rc("vkEnumerateInstanceExtensionProperties", nullptr, &ie_n, inst_exts) == VK_SUCCESS;
    check("inst exts honest",
          ie_ok &&
          has_ext(inst_exts, ie_n, "VK_KHR_surface") &&
          has_ext(inst_exts, ie_n, "VK_KHR_win32_surface") &&
          has_ext(inst_exts, ie_n, "VK_KHR_get_surface_capabilities2") &&
          has_ext(inst_exts, ie_n, "VK_KHR_get_physical_device_properties2") &&
          !has_ext(inst_exts, ie_n, "VK_KHR_android_surface"));

    // 2. Negative vkCreateInstance tests
    const char* bad_layer = "VK_LAYER_DOES_NOT_EXIST";
    InstInfo ci_layer{1, nullptr, 0, nullptr, 1, &bad_layer, 0, nullptr};
    Handle tmp_inst = nullptr;
    check("reject bad inst layer", call_rc("vkCreateInstance", &ci_layer, nullptr, &tmp_inst) == VK_ERROR_LAYER_NOT_PRESENT && !tmp_inst);

    const char* bad_iext = "VK_KHR_android_surface";
    InstInfo ci_ext{1, nullptr, 0, nullptr, 0, nullptr, 1, &bad_iext};
    check("reject android surface ext", call_rc("vkCreateInstance", &ci_ext, nullptr, &tmp_inst) == VK_ERROR_EXTENSION_NOT_PRESENT && !tmp_inst);

    AppInfo bad_app{0, nullptr, "t", 1, "e", 1, (2u << 22)};
    InstInfo ci_ver{1, nullptr, 0, &bad_app, 0, nullptr, 0, nullptr};
    check("reject vulkan 2.0 inst", call_rc("vkCreateInstance", &ci_ver, nullptr, &tmp_inst) == VK_ERROR_INCOMPATIBLE_DRIVER && !tmp_inst);

    // 3. Positive vkCreateInstance with supported Win32 extensions
    const char* good_iexts[] = {"VK_KHR_surface", "VK_KHR_win32_surface", "VK_KHR_get_surface_capabilities2", "VK_KHR_get_physical_device_properties2"};
    AppInfo good_app{0, nullptr, "vk_caps", 1, "pntvk_test", 1, (1u << 22)};
    InstInfo ci_ok{1, nullptr, 0, &good_app, 0, nullptr, 4, good_iexts};
    Handle instance = nullptr;
    const VkResult ci_rc = call_rc("vkCreateInstance", &ci_ok, nullptr, &instance);
    if (ci_rc != VK_SUCCESS || !instance) {
        std::printf("create instance fail: %d (instance=%p)\n", ci_rc, instance);
        return 2;
    }

    Handle gpus[8] = {};
    uint32_t gpu_n = 8;
    const VkResult epd_rc = call_rc("vkEnumeratePhysicalDevices", instance, &gpu_n, gpus);
    if (epd_rc != VK_SUCCESS || !gpu_n) {
        std::printf("enum physical devices fail: %d (count=%u)\n", epd_rc, gpu_n);
        call_void("vkDestroyInstance", instance, nullptr);
        return 3;
    }
    Handle pd = gpus[0];

    // 4. Device extensions honest enumeration
    uint32_t de_n = 0;
    ExtensionProps dev_exts[16]{};
    const bool de_enum_ok = call_rc("vkEnumerateDeviceExtensionProperties", pd, nullptr, &de_n, nullptr) == VK_SUCCESS &&
                            (de_n >= 1 && de_n <= 6) &&
                            call_rc("vkEnumerateDeviceExtensionProperties", pd, nullptr, &de_n, dev_exts) == VK_SUCCESS;
    const bool has_sdp_ext = de_enum_ok && has_ext(dev_exts, de_n, "VK_KHR_shader_draw_parameters");
    const bool de_ok = de_enum_ok &&
                       has_ext(dev_exts, de_n, "VK_KHR_swapchain") &&
                       !has_ext(dev_exts, de_n, "VK_EXT_robustness2");
    check("dev exts honest", de_ok);

    // 5. Properties, Properties2, Features, Features2 (with pNext chain + unknown sentinel), Memory2, Queues2
    Guarded<Props> g1;
    Guarded<Props2> g2;
    g2.val.sType = 1000059001u;
    g2.val.pNext = nullptr;
    call_void("vkGetPhysicalDeviceProperties", pd, &g1.val);
    call_void("vkGetPhysicalDeviceProperties2", pd, &g2.val);
    const Props& p1 = g1.val;
    const Props2& p2 = g2.val;
    const bool p1_canary_ok = g1.ok();
    const bool p2_canary_ok = g2.ok();
    const bool ver10_ok = (p1.apiVersion >> 22) == 1u && ((p1.apiVersion >> 12) & 0x3FFu) == 0u;
    const bool api_eq = p1.apiVersion == p2.props.apiVersion;
    const bool vendor_eq = p1.vendorID == p2.props.vendorID;
    const bool name_eq = std::strcmp(p1.deviceName, p2.props.deviceName) == 0;
    const bool limits_eq = std::memcmp(&p1.limits, &p2.props.limits, sizeof(p1.limits)) == 0;
    const auto is_pow2 = [](uint64_t v) { return v > 0 && (v & (v - 1)) == 0; };
    const bool aligns_ok = is_pow2(p1.limits.minMemoryMapAlignment) &&
                           is_pow2(p1.limits.minTexelBufferOffsetAlignment) &&
                           is_pow2(p1.limits.minUniformBufferOffsetAlignment) &&
                           is_pow2(p1.limits.minStorageBufferOffsetAlignment) &&
                           is_pow2(p1.limits.optimalBufferCopyOffsetAlignment) &&
                           is_pow2(p1.limits.nonCoherentAtomSize);
    const bool props_ok = p1_canary_ok && p2_canary_ok && ver10_ok && api_eq && vendor_eq && name_eq && limits_eq && aligns_ok;
    check("props2 match+ver 1.0", props_ok);
    if (!props_ok) {
        std::printf("  props diag: sizeof(Props)=%zu sizeof(Props2)=%zu offset(props)=%zu sizeof(Limits)=%zu\n",
                    sizeof(Props), sizeof(Props2), offsetof(Props2, props), sizeof(Limits));
        std::printf("  p1: api=0x%08x (%u.%u.%u) vendor=0x%04x dev=0x%08x name='%.*s' canary_pre=%d canary_post=%d\n",
                    p1.apiVersion, (p1.apiVersion >> 22), (p1.apiVersion >> 12) & 0x3FFu, p1.apiVersion & 0xFFFu,
                    p1.vendorID, p1.deviceID, 255, p1.deviceName, g1.bad_pre(), g1.bad_post());
        std::printf("  p2: api=0x%08x (%u.%u.%u) vendor=0x%04x dev=0x%08x name='%.*s' canary_pre=%d canary_post=%d\n",
                    p2.props.apiVersion, (p2.props.apiVersion >> 22), (p2.props.apiVersion >> 12) & 0x3FFu, p2.props.apiVersion & 0xFFFu,
                    p2.props.vendorID, p2.props.deviceID, 255, p2.props.deviceName, g2.bad_pre(), g2.bad_post());
        std::printf("  aligns: map=%llu texel=%llu ubo=%llu sbo=%llu copy=%llu atom=%llu\n",
                    static_cast<unsigned long long>(p1.limits.minMemoryMapAlignment),
                    static_cast<unsigned long long>(p1.limits.minTexelBufferOffsetAlignment),
                    static_cast<unsigned long long>(p1.limits.minUniformBufferOffsetAlignment),
                    static_cast<unsigned long long>(p1.limits.minStorageBufferOffsetAlignment),
                    static_cast<unsigned long long>(p1.limits.optimalBufferCopyOffsetAlignment),
                    static_cast<unsigned long long>(p1.limits.nonCoherentAtomSize));
        std::printf("  cmp: ver10=%d api_eq=%d vendor_eq=%d name_eq=%d limits_eq=%d aligns_ok=%d c1=%d c2=%d\n",
                    ver10_ok ? 1 : 0, api_eq ? 1 : 0, vendor_eq ? 1 : 0, name_eq ? 1 : 0,
                    limits_eq ? 1 : 0, aligns_ok ? 1 : 0, p1_canary_ok ? 1 : 0, p2_canary_ok ? 1 : 0);
    }

    Features f1{};
    Guarded<UnknownPNext> q_unk;
    Guarded<Robustness2Features> q_r2;
    Guarded<SdpFeatures> q_sdp;
    Guarded<Vk13Features> q_vk13;
    Guarded<Vk12Features> q_vk12;
    Guarded<Vk11Features> q_vk11;
    Guarded<Features2> gf2;
    std::memset(q_vk11.val.fields, 0xCD, sizeof(q_vk11.val.fields));
    std::memset(q_vk12.val.fields, 0xCD, sizeof(q_vk12.val.fields));
    std::memset(q_vk13.val.fields, 0xCD, sizeof(q_vk13.val.fields));
    std::memset(q_r2.val.fields, 0xCD, sizeof(q_r2.val.fields));
    q_sdp.val.shaderDrawParameters = 0xCDCDCDCDu;
    q_unk.val = {0x7FFFFFFEu, nullptr, {0xDEADBEEFu, 0xCAFEBABEu}};
    q_r2.val.sType = 1000286000u; q_r2.val.pNext = &q_unk.val;
    q_sdp.val.sType = 1000063000u; q_sdp.val.pNext = &q_r2.val;
    q_vk13.val.sType = 53u; q_vk13.val.pNext = &q_sdp.val;
    q_vk12.val.sType = 51u; q_vk12.val.pNext = &q_vk13.val;
    q_vk11.val.sType = 49u; q_vk11.val.pNext = &q_vk12.val;
    gf2.val.sType = 1000059000u; gf2.val.pNext = &q_vk11.val;
    call_void("vkGetPhysicalDeviceFeatures", pd, &f1);
    call_void("vkGetPhysicalDeviceFeatures2KHR", pd, &gf2.val);
    const bool excluded_clear = !f1.f[3] && !f1.f[4] && !f1.f[5] && !f1.f[10] && !f1.f[11] && !f1.f[13] && !f1.f[44];
    check("features2 match+masked", excluded_clear && std::memcmp(&f1, &gf2.val.features, sizeof(f1)) == 0);

    bool vk11_clean = true;
    for (int i = 0; i < 11; ++i) if (q_vk11.val.fields[i] != 0) vk11_clean = false;
    auto advertised = [&](const char* name) { return has_ext(dev_exts, de_n, name); };
    bool vk12_clean = (q_vk12.val.fields[36] == advertised("VK_EXT_host_query_reset")) &&
                      (q_vk12.val.fields[37] == advertised("VK_KHR_timeline_semaphore")) &&
                      (q_vk12.val.fields[41] == advertised("VK_KHR_vulkan_memory_model")) &&
                      (q_vk12.val.fields[41] || (!q_vk12.val.fields[42] && !q_vk12.val.fields[43]));
    for (int i = 0; i < 47; ++i) if (i != 36 && i != 37 && (i < 41 || i > 43) && q_vk12.val.fields[i] != 0) vk12_clean = false;
    struct RenderingFeature { uint32_t type; void* next; uint32_t enabled; } rendering{1000044003, nullptr, 2};
    Features2 renderingQuery{1000059000u, &rendering, {}};
    call_void("vkGetPhysicalDeviceFeatures2KHR", pd, &renderingQuery);
    bool vk13_clean = q_vk13.val.fields[9] == advertised("VK_KHR_synchronization2") &&
                      !advertised("VK_KHR_dynamic_rendering") && rendering.enabled <= 1 &&
                      rendering.enabled == q_vk13.val.fields[12];
    for (int i = 0; i < 15; ++i) if (i != 9 && i != 12 && q_vk13.val.fields[i] != 0) vk13_clean = false;
    bool r2_clean = true;
    for (int i = 0; i < 3; ++i) if (q_r2.val.fields[i] != 0) r2_clean = false;
    const bool sdp_consistent = (q_vk11.val.fields[11] == q_sdp.val.shaderDrawParameters) &&
                                ((q_sdp.val.shaderDrawParameters != 0) == has_sdp_ext);
    const bool unk_intact = q_unk.val.sType == 0x7FFFFFFEu && q_unk.val.pNext == nullptr &&
                            q_unk.val.sentinel[0] == 0xDEADBEEFu && q_unk.val.sentinel[1] == 0xCAFEBABEu;
    const bool pnext_canaries = gf2.ok() && q_vk11.ok() && q_vk12.ok() && q_vk13.ok() && q_sdp.ok() && q_r2.ok() && q_unk.ok();
    check("features2 pNext safe", vk11_clean && vk12_clean && vk13_clean && r2_clean && sdp_consistent && unk_intact && pnext_canaries);

    const bool has_mdi = (f1.f[9] != 0);
    const bool limits_audited = p1.limits.maxPushConstantsSize == 128u &&
                                p1.limits.maxViewports == 1u &&
                                (rendering.enabled ? (p1.limits.maxColorAttachments >= 4 && p1.limits.maxColorAttachments <= 8) : p1.limits.maxColorAttachments == 1) &&
                                p1.limits.maxFragmentOutputAttachments == p1.limits.maxColorAttachments &&
                                p1.limits.maxVertexInputAttributes == 16u &&
                                p1.limits.maxVertexInputBindings == 16u &&
                                p1.limits.sparseAddressSpaceSize == 0u &&
                                p1.limits.maxBoundDescriptorSets >= 4u &&
                                p1.limits.maxBoundDescriptorSets <= 8u &&
                                (has_mdi ? (p1.limits.maxDrawIndirectCount >= 1u && p1.limits.maxDrawIndirectCount <= 65536u)
                                         : (p1.limits.maxDrawIndirectCount == 1u));
    check("limits audited", limits_audited);

    MemProps2 m2{1000059006u, nullptr, {}};
    call_void("vkGetPhysicalDeviceMemoryProperties2", pd, &m2);
    check("mem2 valid", m2.mem.type_n > 0 && m2.mem.heap_n > 0);

    uint32_t qn = 0;
    call_void("vkGetPhysicalDeviceQueueFamilyProperties2", pd, &qn, nullptr);
    QfProps2 qfs[16]{};
    uint32_t qn_get = qn > 16 ? 16 : qn;
    call_void("vkGetPhysicalDeviceQueueFamilyProperties2", pd, &qn_get, qfs);
    uint32_t gfx_q = 0xFFFFFFFFu;
    bool queues_audited = qn_get > 0;
    for (uint32_t i = 0; i < qn_get; ++i) {
        if ((qfs[i].qf.flags & ~0x7u) || ((qfs[i].qf.flags & 2u) && !(qfs[i].qf.flags & 1u)) != 0 || qfs[i].qf.count != 1u || (qfs[i].qf.ts_bits &&
            (!(qfs[i].qf.flags & 1u) || qfs[i].qf.ts_bits < 36u || qfs[i].qf.ts_bits > 64u || p1.limits.timestampPeriod <= 0))) queues_audited = false;
        if ((qfs[i].qf.flags & 1u) && qfs[i].qf.count > 0 && gfx_q == 0xFFFFFFFFu) gfx_q = i;
    }
    check("queues2 graphics", qn_get > 0 && gfx_q != 0xFFFFFFFFu);
    check("queues audited", queues_audited);

    // 6. Real FormatProperties / FormatProperties2 & ImageFormatProperties / *2
    FormatProps fp1{}; FormatProps2 fp2{1000059002u, nullptr, {}};
    call_void("vkGetPhysicalDeviceFormatProperties", pd, 37u, &fp1);  // R8G8B8A8_UNORM
    call_void("vkGetPhysicalDeviceFormatProperties2", pd, 37u, &fp2);
    check("fmt props real", fp1.optimal != 0 && std::memcmp(&fp1, &fp2.props, sizeof(fp1)) == 0);

    ImageFormatProps ifp1{};
    const VkResult if_ok = call_rc("vkGetPhysicalDeviceImageFormatProperties", pd, 37u, 1u, 0u, 0x13u, 0u, &ifp1);
    ImageFormatInfo2 ifi2{1000059003u, nullptr, 37u, 1u, 0u, 0x13u, 0u};
    ImageFormatProps2 ifp2{1000059003u, nullptr, {}};
    const VkResult if2_ok = call_rc("vkGetPhysicalDeviceImageFormatProperties2", pd, &ifi2, &ifp2);
    check("img fmt props real", if_ok == VK_SUCCESS && if2_ok == VK_SUCCESS && ifp1.w > 0 && ifp1.h > 0 && ifp1.w == ifp2.props.w);

    // Bogus format must fail with VK_ERROR_FORMAT_NOT_SUPPORTED (-11), not fake 4096x4096!
    ImageFormatProps bad_ifp{};
    check("reject bogus img fmt",
          call_rc("vkGetPhysicalDeviceImageFormatProperties", pd, 0u, 1u, 0u, 0x13u, 0u, &bad_ifp) == VK_ERROR_FORMAT_NOT_SUPPORTED);

    // 7. CreateDevice negotiation (negative + positive)
    const float prio = 1.0f;
    QueueInfo qi{2, nullptr, 0, gfx_q, 1, &prio};
    const char* bad_dext = "VK_EXT_robustness2";
    DevInfo di_bad_ext{3, nullptr, 0, 1, &qi, 0, nullptr, 1, &bad_dext, nullptr};
    Handle tmp_dev = nullptr;
    check("reject robustness2 ext", call_rc("vkCreateDevice", pd, &di_bad_ext, nullptr, &tmp_dev) == VK_ERROR_EXTENSION_NOT_PRESENT && !tmp_dev);

    Features bad_feat{};
    bad_feat.f[4] = 1;  // geometryShader (excluded)
    DevInfo di_bad_feat{3, nullptr, 0, 1, &qi, 0, nullptr, 0, nullptr, &bad_feat};
    check("reject geom shader feat", call_rc("vkCreateDevice", pd, &di_bad_feat, nullptr, &tmp_dev) == VK_ERROR_FEATURE_NOT_PRESENT && !tmp_dev);

    Vk11Features vk11_f{49, nullptr, {}};
    vk11_f.fields[8] = 1;  // variablePointers (unsupported)
    DevInfo di_vk11{3, &vk11_f, 0, 1, &qi, 0, nullptr, 0, nullptr, nullptr};
    check("reject vk11 pNext feat", call_rc("vkCreateDevice", pd, &di_vk11, nullptr, &tmp_dev) == VK_ERROR_FEATURE_NOT_PRESENT && !tmp_dev);

    Vk12Features vk12_f{51, nullptr, {}};
    vk12_f.fields[38] = 1;  // bufferDeviceAddress (unsupported)
    DevInfo di_vk12{3, &vk12_f, 0, 1, &qi, 0, nullptr, 0, nullptr, nullptr};
    check("reject vk12 pNext feat", call_rc("vkCreateDevice", pd, &di_vk12, nullptr, &tmp_dev) == VK_ERROR_FEATURE_NOT_PRESENT && !tmp_dev);

    Vk13Features vk13_f{53, nullptr, {}};
    vk13_f.fields[14] = 1;  // maintenance4 (unsupported)
    DevInfo di_vk13{3, &vk13_f, 0, 1, &qi, 0, nullptr, 0, nullptr, nullptr};
    check("reject vk13 pNext feat", call_rc("vkCreateDevice", pd, &di_vk13, nullptr, &tmp_dev) == VK_ERROR_FEATURE_NOT_PRESENT && !tmp_dev);

    Robustness2Features r2_f{1000286000u, nullptr, {1, 0, 1}};
    DevInfo di_r2{3, &r2_f, 0, 1, &qi, 0, nullptr, 0, nullptr, nullptr};
    check("reject r2 pNext feat", call_rc("vkCreateDevice", pd, &di_r2, nullptr, &tmp_dev) == VK_ERROR_FEATURE_NOT_PRESENT && !tmp_dev);

    Vk11Features conflict_vk11{49, nullptr, {}};
    SdpFeatures conflict_sdp{1000063000u, &conflict_vk11, 0};
    DevInfo di_conflict{3, &conflict_sdp, 0, 1, &qi, 0, nullptr, 0, nullptr, nullptr};
    check("reject vk11+sdp conflict", call_rc("vkCreateDevice", pd, &di_conflict, nullptr, &tmp_dev) == VK_ERROR_INITIALIZATION_FAILED && !tmp_dev);

    UnknownPNext cyc_a{0x7FFFFFFEu, nullptr, {1, 2}};
    cyc_a.pNext = &cyc_a;
    DevInfo di_cyc{3, &cyc_a, 0, 1, &qi, 0, nullptr, 0, nullptr, nullptr};
    check("reject pNext cycle", call_rc("vkCreateDevice", pd, &di_cyc, nullptr, &tmp_dev) == VK_ERROR_INITIALIZATION_FAILED && !tmp_dev);

    QueueInfo qi_bad_fam{2, nullptr, 0, 99u, 1, &prio};
    DevInfo di_bad_q{3, nullptr, 0, 1, &qi_bad_fam, 0, nullptr, 0, nullptr, nullptr};
    check("reject bad queue fam", call_rc("vkCreateDevice", pd, &di_bad_q, nullptr, &tmp_dev) != VK_SUCCESS && !tmp_dev);

    // Positive CreateDevice with VK_KHR_swapchain (+ optional shaderDrawParameters & ignored unknown pNext)
    Features good_feat{};
    good_feat.f[0] = f1.f[0];   // robustBufferAccess if supported
    good_feat.f[1] = f1.f[1];   // fullDrawIndexUint32 if supported
    good_feat.f[9] = f1.f[9];   // multiDrawIndirect if supported
    good_feat.f[19] = f1.f[19]; // samplerAnisotropy if supported
    UnknownPNext unk_dev{0x7FFFFFFEu, nullptr, {0x11223344u, 0x55667788u}};
    SdpFeatures sdp_dev{1000063000u, &unk_dev, has_sdp_ext ? 1u : 0u};
    const char* good_dexts[2] = {"VK_KHR_swapchain", "VK_KHR_shader_draw_parameters"};
    DevInfo di_ok{3, &sdp_dev, 0, 1, &qi, 0, nullptr, has_sdp_ext ? 2u : 1u, good_dexts, &good_feat};
    Handle device = nullptr;
    check("create dev negotiated",
          call_rc("vkCreateDevice", pd, &di_ok, nullptr, &device) == VK_SUCCESS &&
              device != nullptr &&
              unk_dev.sentinel[0] == 0x11223344u &&
              unk_dev.sentinel[1] == 0x55667788u);

    Handle sdp_neg_dev = nullptr;
    Vk11Features sdp_vk11{49, nullptr, {}};
    sdp_vk11.fields[11] = 1;  // shaderDrawParameters
    DevInfo di_sdp_vk11{3, &sdp_vk11, 0, 1, &qi, 0, nullptr, 0, nullptr, nullptr};
    const VkResult sdp_rc = call_rc("vkCreateDevice", pd, &di_sdp_vk11, nullptr, &sdp_neg_dev);
    const bool sdp_neg_ok = has_sdp_ext ? (sdp_rc == VK_SUCCESS && sdp_neg_dev != nullptr)
                                        : (sdp_rc == VK_ERROR_FEATURE_NOT_PRESENT && !sdp_neg_dev);
    if (sdp_neg_dev) call_void("vkDestroyDevice", sdp_neg_dev, nullptr);
    check("sdp vk11 negotiated", sdp_neg_ok);

    Handle q_ok = nullptr, q_bad = reinterpret_cast<Handle>(1);
    call_void("vkGetDeviceQueue", device, gfx_q, 0u, &q_ok);
    call_void("vkGetDeviceQueue", device, gfx_q, 1u, &q_bad);
    check("get device queue checked", q_ok != nullptr && q_bad == nullptr);

    // 8. Win32 surface + WSI2 + Swapchain validation
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PntVkCapsTest";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"pntvk 1C", WS_OVERLAPPEDWINDOW, 40, 40, 320, 240, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) {
        call_void("vkDestroyDevice", device, nullptr);
        call_void("vkDestroyInstance", instance, nullptr);
        return std::puts("no window"), 2;
    }
    ShowWindow(hwnd, SW_SHOW);

    Win32SurfaceInfo wsi{1000009000u, nullptr, 0, wc.hInstance, hwnd};
    H surface = 0;
    check("win32 surface", call_rc("vkCreateWin32SurfaceKHR", instance, &wsi, nullptr, &surface) == VK_SUCCESS && surface != 0);

    uint32_t sup = 0;
    const uint32_t w32_sup = call_u32("vkGetPhysicalDeviceWin32PresentationSupportKHR", pd, gfx_q);
    check("surface+win32 support",
          call_rc("vkGetPhysicalDeviceSurfaceSupportKHR", pd, gfx_q, surface, &sup) == VK_SUCCESS && sup == 1 && w32_sup == 1);
    check("reject bad sup qfam",
          call_rc("vkGetPhysicalDeviceSurfaceSupportKHR", pd, 99u, surface, &sup) != VK_SUCCESS);

    SurfaceInfo2 si2{1000119000u, nullptr, surface};
    SurfaceCaps2 caps2{1000119001u, nullptr, {}};
    SurfaceFormat2 fmts2[8]{};
    uint32_t fc = 8;
    const bool wsi2_ok = call_rc("vkGetPhysicalDeviceSurfaceCapabilities2KHR", pd, &si2, &caps2) == VK_SUCCESS &&
                         caps2.caps.min_c == 2 && caps2.caps.usage == 0x13u &&
                         call_rc("vkGetPhysicalDeviceSurfaceFormats2KHR", pd, &si2, &fc, fmts2) == VK_SUCCESS && fc > 0;
    check("wsi2 caps+formats", wsi2_ok);

    // Negative swapchain tests
    H sw = 0;
    const uint32_t sw_fmt = fc > 0 ? fmts2[0].fmt.format : 44u;
    SwapchainInfo sci_bad_usage{1000001000u, nullptr, 0, surface, 2, sw_fmt, 0, {160, 120}, 1, 0x20u, 0, 0, nullptr, 1, 1, 2, 1, 0};
    check("reject bad sw usage", call_rc("vkCreateSwapchainKHR", device, &sci_bad_usage, nullptr, &sw) != VK_SUCCESS && sw == 0);

    SwapchainInfo sci_bad_mode{1000001000u, nullptr, 0, surface, 2, sw_fmt, 0, {160, 120}, 1, 0x13u, 0, 0, nullptr, 1, 1, 3u, 1, 0};
    check("reject bad sw mode", call_rc("vkCreateSwapchainKHR", device, &sci_bad_mode, nullptr, &sw) != VK_SUCCESS && sw == 0);

    SwapchainInfo sci_bad_alpha{1000001000u, nullptr, 0, surface, 2, sw_fmt, 0, {160, 120}, 1, 0x13u, 0, 0, nullptr, 1, 2u, 2, 1, 0};
    check("reject bad sw alpha", call_rc("vkCreateSwapchainKHR", device, &sci_bad_alpha, nullptr, &sw) != VK_SUCCESS && sw == 0);

    SwapchainInfo sci_bad_fmt{1000001000u, nullptr, 0, surface, 2, 100u, 0, {160, 120}, 1, 0x13u, 0, 0, nullptr, 1, 1, 2, 1, 0};
    check("reject bad sw fmt", call_rc("vkCreateSwapchainKHR", device, &sci_bad_fmt, nullptr, &sw) != VK_SUCCESS && sw == 0);

    SwapchainInfo sci_bad_share{1000001000u, nullptr, 0, surface, 2, sw_fmt, 0, {160, 120}, 1, 0x13u, 1u, 0, nullptr, 1, 1, 2, 1, 0};
    check("reject concurrent sw", call_rc("vkCreateSwapchainKHR", device, &sci_bad_share, nullptr, &sw) == VK_ERROR_FEATURE_NOT_PRESENT && sw == 0);

    // Positive swapchain with COLOR_ATTACHMENT_BIT only (daemon adds TRANSFER_SRC internally)
    SwapchainInfo sci_ok{1000001000u, nullptr, 0, surface, 2, sw_fmt, 0, {160, 120}, 1, 0x10u, 0, 0, nullptr, 1, 1, 2, 1, 0};
    const bool sw_ok = call_rc("vkCreateSwapchainKHR", device, &sci_ok, nullptr, &sw) == VK_SUCCESS && sw != 0;
    check("create sw color-only", sw_ok);
    if (sw) call_void("vkDestroySwapchainKHR", device, sw, nullptr);

    call_void("vkDestroySurfaceKHR", instance, surface, nullptr);
    call_void("vkDestroyDevice", device, nullptr);
    call_void("vkDestroyInstance", instance, nullptr);
    DestroyWindow(hwnd);

    if (g_failed) return std::puts("fail"), 1;
    std::puts("done");
    return 0;
}
