// Tests pntvk.dll Win32 swapchain presentation, resize/recreation, RGBA/BGRA formats, and cleanup.
#include <windows.h>

#include <cstdint>
#include <cstdio>

using Handle = void*;
using H = uint64_t;

struct Win32SurfaceInfo { uint32_t type; const void* next; uint32_t flags; HINSTANCE inst; HWND hwnd; };
struct Extent2D { uint32_t width, height; };
struct SwapchainInfo {
    uint32_t type; const void* next; uint32_t flags; H surface; uint32_t min_images, format, color_space;
    Extent2D extent; uint32_t layers, usage, sharing, families; const uint32_t* family;
    uint32_t pre_transform, alpha, present_mode, clipped; H old_swapchain;
};
struct PresentInfo {
    uint32_t type; const void* next; uint32_t waits; const H* wait; uint32_t count;
    const H* swapchains; const uint32_t* indices; int* results;
};
struct SurfaceCaps { uint32_t min_c, max_c; Extent2D cur, min_e, max_e; uint32_t layers, trans, cur_trans, alpha, usage; };
struct SurfaceFormat { uint32_t format, space; };
struct ViewInfo { uint32_t type; const void* next; uint32_t flags; H image; uint32_t kind, format, map[4], aspect, mip, mips, layer, layers; };
struct Attachment { uint32_t flags, format, samples, load, store, sload, sstore, before, after; };
struct Ref { uint32_t att, layout; };
struct Subpass { uint32_t flags, point, inputs; const Ref* input; uint32_t colors; const Ref *color, *resolve, *depth; uint32_t keeps; const uint32_t* keep; };
struct PassInfo { uint32_t type; const void* next; uint32_t flags, atts; const Attachment* att; uint32_t subs; const Subpass* sub; uint32_t deps; const void* dep; };
struct FrameInfo { uint32_t type; const void* next; uint32_t flags; H pass; uint32_t views; const H* view; uint32_t width, height, layers; };
struct PoolInfo { uint32_t type; const void* next; uint32_t flags, family; };
struct CmdAlloc { uint32_t type; const void* next; H pool; uint32_t level, count; };
struct BeginInfo { uint32_t type; const void* next; uint32_t flags; const void* inherit; };
struct Rect2D { int32_t x, y; uint32_t w, h; };
struct PassBegin { uint32_t type; const void* next; H pass, frame; Rect2D area; uint32_t clears; const float* clear; };
struct Submit { uint32_t type; const void* next; uint32_t waits; const H* wait; const uint32_t* stage; uint32_t cmds; const Handle* cmd; uint32_t signals; const H* signal; };
struct SemInfo { uint32_t type; const void* next; uint32_t flags; };
struct FenceInfo { uint32_t type; const void* next; uint32_t flags; };

using Fn = void (*)();
static Fn(WINAPI* g_proc)(Handle, const char*);

template <typename... A>
static int call(const char* name, A... args) {
    auto f = reinterpret_cast<int(WINAPI*)(A...)>(g_proc(nullptr, name));
    if (!f) {
        std::printf("no %s\n", name);
        return -100;
    }
    return f(args...);
}

static void show(const char* what, int r) { std::printf("%s: %d\n", what, r); }

static bool render_and_present(Handle device, Handle queue, H pool, Handle cmd, H fence, H acq_sem, H ren_sem,
                               H swapchain, uint32_t format, uint32_t w, uint32_t h, const float color[4]) {
    uint32_t img_count = 0;
    if (call("vkGetSwapchainImagesKHR", device, swapchain, &img_count, nullptr) || !img_count) return false;
    H imgs[8] = {};
    if (img_count > 8) img_count = 8;
    if (call("vkGetSwapchainImagesKHR", device, swapchain, &img_count, imgs)) return false;

    Attachment att{0, format, 1, 1, 0, 2, 1, 0, 1000001002u};  // UNDEFINED -> PRESENT_SRC_KHR
    Ref cref{0, 2};
    Subpass sub{0, 0, 0, nullptr, 1, &cref, nullptr, nullptr, 0, nullptr};
    PassInfo pi{38, nullptr, 0, 1, &att, 1, &sub, 0, nullptr};
    H pass = 0;
    if (call("vkCreateRenderPass", device, &pi, nullptr, &pass)) return false;

    H views[8] = {}, fbs[8] = {};
    for (uint32_t i = 0; i < img_count; ++i) {
        ViewInfo vi{15, nullptr, 0, imgs[i], 1, format, {}, 1, 0, 1, 0, 1};
        if (call("vkCreateImageView", device, &vi, nullptr, &views[i])) return false;
        FrameInfo fi{37, nullptr, 0, pass, 1, &views[i], w, h, 1};
        if (call("vkCreateFramebuffer", device, &fi, nullptr, &fbs[i])) return false;
    }

    uint32_t idx = 0;
    if (call("vkAcquireNextImageKHR", device, swapchain, uint64_t{5000000000}, acq_sem, H{0}, &idx)) return false;
    if (idx >= img_count) return false;

    BeginInfo bi{42, nullptr, 1, nullptr};
    if (call("vkBeginCommandBuffer", cmd, &bi)) return false;
    PassBegin pb{43, nullptr, pass, fbs[idx], {0, 0, w, h}, 1, color};
    call("vkCmdBeginRenderPass", cmd, &pb, 0u);
    call("vkCmdEndRenderPass", cmd);
    if (call("vkEndCommandBuffer", cmd)) return false;

    uint32_t wait_stage = 0x400;  // VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
    Submit sub_info{4, nullptr, 1, &acq_sem, &wait_stage, 1, &cmd, 1, &ren_sem};
    if (call("vkQueueSubmit", queue, 1u, &sub_info, fence)) return false;
    if (call("vkWaitForFences", device, 1u, &fence, 1u, uint64_t{5000000000})) return false;
    call("vkResetFences", device, 1u, &fence);

    int res = -1;
    PresentInfo pri{1000001001u, nullptr, 1, &ren_sem, 1, &swapchain, &idx, &res};
    int pr = call("vkQueuePresentKHR", queue, &pri);

    call("vkDeviceWaitIdle", device);
    for (uint32_t i = 0; i < img_count; ++i) {
        call("vkDestroyFramebuffer", device, fbs[i], nullptr);
        call("vkDestroyImageView", device, views[i], nullptr);
    }
    call("vkDestroyRenderPass", device, pass, nullptr);
    (void)pool;
    return pr == 0 && res == 0;
}

static void hold_window(DWORD ms) {
    const DWORD end = GetTickCount() + ms;
    MSG msg{};
    while (static_cast<LONG>(end - GetTickCount()) > 0) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(16);
    }
}

int main() {
#ifdef __x86_64__
    HMODULE icd = LoadLibraryW(L"pntvk64.dll");
#else
    HMODULE icd = LoadLibraryW(L"pntvk.dll");
#endif
    if (!icd) return std::puts("no pntvk.dll"), 1;
    g_proc = reinterpret_cast<decltype(g_proc)>(reinterpret_cast<void*>(GetProcAddress(icd, "vk_icdGetInstanceProcAddr")));
    if (!g_proc) return std::puts("no vk_icdGetInstanceProcAddr"), 1;

    Handle instance = nullptr, gpus[8] = {}, device = nullptr, queue = nullptr;
    uint32_t n = 8;
    if (call("vkCreateInstance", nullptr, nullptr, &instance) || call("vkEnumeratePhysicalDevices", instance, &n, gpus) || !n)
        return std::puts("gpu: none"), 0;
    show("device", call("vkCreateDevice", gpus[0], nullptr, nullptr, &device));
    call("vkGetDeviceQueue", device, 0u, 0u, &queue);

    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PntVkPresentTest";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"pntvk", WS_OVERLAPPEDWINDOW, 40, 40, 320, 240, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return std::puts("no window"), 2;
    ShowWindow(hwnd, SW_SHOW);

    Win32SurfaceInfo si{1000009000u, nullptr, 0, wc.hInstance, hwnd};
    H surface = 0;
    show("surface", call("vkCreateWin32SurfaceKHR", instance, &si, nullptr, &surface));
    uint32_t sup = 0, fc = 0, mc = 0;
    SurfaceCaps caps{};
    SurfaceFormat fmts[8]{};
    uint32_t modes[8]{};
    call("vkGetPhysicalDeviceSurfaceSupportKHR", gpus[0], 0u, surface, &sup);
    call("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", gpus[0], surface, &caps);
    call("vkGetPhysicalDeviceSurfaceFormatsKHR", gpus[0], surface, &fc, nullptr);
    if (fc > 8) fc = 8;
    call("vkGetPhysicalDeviceSurfaceFormatsKHR", gpus[0], surface, &fc, fmts);
    call("vkGetPhysicalDeviceSurfacePresentModesKHR", gpus[0], surface, &mc, nullptr);
    if (mc > 8) mc = 8;
    call("vkGetPhysicalDeviceSurfacePresentModesKHR", gpus[0], surface, &mc, modes);
    show("support", sup != 0);

    H pool = 0;
    Handle cmd = nullptr;
    PoolInfo pi{39, nullptr, 2, 0};
    call("vkCreateCommandPool", device, &pi, nullptr, &pool);
    CmdAlloc ca{40, nullptr, pool, 0, 1};
    call("vkAllocateCommandBuffers", device, &ca, &cmd);
    SemInfo semi{9, nullptr, 0};
    FenceInfo fi{8, nullptr, 0};
    H acq_sem = 0, ren_sem = 0, fence = 0;
    call("vkCreateSemaphore", device, &semi, nullptr, &acq_sem);
    call("vkCreateSemaphore", device, &semi, nullptr, &ren_sem);
    call("vkCreateFence", device, &fi, nullptr, &fence);

    // 1. Present BGRA frame (320x240)
    H sw1 = 0, sw2 = 0, sw3 = 0;
    SwapchainInfo sci{1000001000u, nullptr, 0, surface, 2, 44, 0, {320, 240}, 1, 0x13, 0, 0, nullptr, 1, 1, 2, 1, 0};
    show("swapchain bgra", call("vkCreateSwapchainKHR", device, &sci, nullptr, &sw1));
    const float red[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    show("present bgra", render_and_present(device, queue, pool, cmd, fence, acq_sem, ren_sem, sw1, 44, 320, 240, red) ? 0 : -1);
    hold_window(2500);

    // 2. Resize window and create overlapping swapchain with oldSwapchain
    SetWindowPos(hwnd, nullptr, 40, 40, 480, 320, SWP_NOZORDER);
    sci.extent = {480, 320};
    sci.old_swapchain = sw1;
    show("swapchain resized", call("vkCreateSwapchainKHR", device, &sci, nullptr, &sw2));
    const float green[4] = {0.0f, 1.0f, 0.0f, 1.0f};
    show("present resized", render_and_present(device, queue, pool, cmd, fence, acq_sem, ren_sem, sw2, 44, 480, 320, green) ? 0 : -1);
    hold_window(2500);
    call("vkDestroySwapchainKHR", device, sw1, nullptr);
    call("vkDestroySwapchainKHR", device, sw2, nullptr);

    // 3. Present RGBA frame
    sci.format = 37;
    sci.old_swapchain = 0;
    sci.extent = {240, 180};
    show("swapchain rgba", call("vkCreateSwapchainKHR", device, &sci, nullptr, &sw3));
    const float blue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    show("present rgba", render_and_present(device, queue, pool, cmd, fence, acq_sem, ren_sem, sw3, 37, 240, 180, blue) ? 0 : -1);
    hold_window(2500);
    call("vkDestroySwapchainKHR", device, sw3, nullptr);

    // Cleanup
    call("vkDestroyFence", device, fence, nullptr);
    call("vkDestroySemaphore", device, ren_sem, nullptr);
    call("vkDestroySemaphore", device, acq_sem, nullptr);
    call("vkDestroyCommandPool", device, pool, nullptr);
    call("vkDestroySurfaceKHR", instance, surface, nullptr);
    call("vkDestroyDevice", device, nullptr);
    call("vkDestroyInstance", instance, nullptr);
    DestroyWindow(hwnd);
    std::puts("done");
    return 0;
}
