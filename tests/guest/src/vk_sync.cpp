// Phase 1B/1C stability test for pntvk.dll: accurate surface extent, pre-recorded CB reuse,
// re-recorded CBs with explicit barriers and restore_layout, abandoned unsubmitted CB safety,
// void-typed vkDestroyImage guard verification (image remains alive), multi-semaphore/array-layer
// guards, repeated overlapping resize, full cleanup, and strict non-zero exit codes on failure.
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
struct ViewInfo { uint32_t type; const void* next; uint32_t flags; H image; uint32_t kind, format, map[4], aspect, mip, mips, layer, layers; };
struct MemReqs { uint64_t size, alignment; uint32_t memory_type_bits; };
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
struct ImageBarrier {
    uint32_t type; const void* next; uint32_t src_acc, dst_acc, old_layout, new_layout, src_q, dst_q;
    H image; uint32_t aspect, base_mip, mips, base_layer, layers;
};

constexpr uint32_t kLayoutUndefined = 0;
constexpr uint32_t kLayoutGeneral = 1;
constexpr uint32_t kLayoutColorAtt = 2;
constexpr uint32_t kLayoutPresent = 1000001002u;
constexpr uint32_t kStageColorOut = 0x400u;
constexpr uint32_t kStageTransfer = 0x1000u;
constexpr uint32_t kAccColorWrite = 0x100u;
constexpr uint32_t kAccTransferRead = 0x800u;
constexpr uint32_t kFmtBgra = 44u;
constexpr uint32_t kFmtRgba = 37u;

using Fn = void (*)();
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

static void show_bool(const char* what, bool ok) {
    if (!ok) g_failed = true;
    std::printf("%s: %d\n", what, ok ? 1 : 0);
}

static void show_rc(const char* what, int r) {
    if (r != 0) g_failed = true;
    std::printf("%s: %d\n", what, r);
}

static void pump(DWORD ms) {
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

static void set_client_size(HWND hwnd, int cw, int ch) {
    RECT r{0, 0, cw, ch};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    SetWindowPos(hwnd, nullptr, 30, 30, r.right - r.left, r.bottom - r.top, SWP_NOZORDER);
    pump(50);
}

static bool check_extent(Handle gpu, H surface, HWND hwnd) {
    RECT cr{};
    if (!GetClientRect(hwnd, &cr)) return false;
    SurfaceCaps caps{};
    if (call_rc("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", gpu, surface, &caps) != 0) return false;
    const uint32_t ew = static_cast<uint32_t>(cr.right - cr.left);
    const uint32_t eh = static_cast<uint32_t>(cr.bottom - cr.top);
    return caps.cur.width == ew && caps.cur.height == eh &&
           caps.max_e.width <= 8192u && caps.max_e.height <= 8192u &&
           caps.cur.width <= caps.max_e.width && caps.cur.height <= caps.max_e.height;
}

struct SwPack {
    H sw = 0, pass = 0;
    uint32_t count = 0, w = 0, h = 0, fmt = 0;
    H imgs[8] = {}, views[8] = {}, fbs[8] = {};
};

static bool create_sw_pack(Handle device, H surface, H old_sw, uint32_t fmt, uint32_t w, uint32_t h,
                           uint32_t final_layout, SwPack& out) {
    out = {};
    out.w = w;
    out.h = h;
    out.fmt = fmt;
    SwapchainInfo sci{1000001000u, nullptr, 0, surface, 2, fmt, 0, {w, h}, 1, 0x13, 0, 0, nullptr, 1, 1, 2, 1, old_sw};
    if (call_rc("vkCreateSwapchainKHR", device, &sci, nullptr, &out.sw) != 0) return false;
    if (call_rc("vkGetSwapchainImagesKHR", device, out.sw, &out.count, nullptr) != 0 || !out.count || out.count > 8) return false;
    if (call_rc("vkGetSwapchainImagesKHR", device, out.sw, &out.count, out.imgs) != 0) return false;

    Attachment att{0, fmt, 1, 1, 0, 2, 1, kLayoutUndefined, final_layout};
    Ref cref{0, kLayoutColorAtt};
    Subpass sub{0, 0, 0, nullptr, 1, &cref, nullptr, nullptr, 0, nullptr};
    PassInfo pi{38, nullptr, 0, 1, &att, 1, &sub, 0, nullptr};
    if (call_rc("vkCreateRenderPass", device, &pi, nullptr, &out.pass) != 0) return false;

    for (uint32_t i = 0; i < out.count; ++i) {
        ViewInfo vi{15, nullptr, 0, out.imgs[i], 1, fmt, {}, 1, 0, 1, 0, 1};
        if (call_rc("vkCreateImageView", device, &vi, nullptr, &out.views[i]) != 0) return false;
        FrameInfo fi{37, nullptr, 0, out.pass, 1, &out.views[i], w, h, 1};
        if (call_rc("vkCreateFramebuffer", device, &fi, nullptr, &out.fbs[i]) != 0) return false;
    }
    return true;
}

static void destroy_sw_pack(Handle device, SwPack& p) {
    if (call_rc("vkDeviceWaitIdle", device) != 0) g_failed = true;
    for (uint32_t i = 0; i < p.count; ++i) {
        if (p.fbs[i]) call_void("vkDestroyFramebuffer", device, p.fbs[i], nullptr);
        if (p.views[i]) call_void("vkDestroyImageView", device, p.views[i], nullptr);
    }
    if (p.pass) call_void("vkDestroyRenderPass", device, p.pass, nullptr);
    if (p.sw) call_void("vkDestroySwapchainKHR", device, p.sw, nullptr);
    p = {};
}

static bool submit_and_present(Handle device, Handle queue, Handle cmd, H fence, H acq_sem, H ren_sem,
                               H sw, uint32_t idx) {
    uint32_t wait_stage = kStageColorOut;
    Submit sub_info{4, nullptr, 1, &acq_sem, &wait_stage, 1, &cmd, 1, &ren_sem};
    if (call_rc("vkQueueSubmit", queue, 1u, &sub_info, fence) != 0) return false;
    if (call_rc("vkWaitForFences", device, 1u, &fence, 1u, uint64_t{5000000000}) != 0) return false;
    if (call_rc("vkResetFences", device, 1u, &fence) != 0) return false;
    int res = -1;
    PresentInfo pri{1000001001u, nullptr, 1, &ren_sem, 1, &sw, &idx, &res};
    return call_rc("vkQueuePresentKHR", queue, &pri) == 0 && res == 0;
}

static bool run_cycle(Handle instance, Handle gpu, HWND hwnd, H surface, bool full_suite) {
    Handle device = nullptr, queue = nullptr;
    if (call_rc("vkCreateDevice", gpu, nullptr, nullptr, &device) != 0 || !device) return false;
    if (!call_void("vkGetDeviceQueue", device, 0u, 0u, &queue) || !queue) {
        call_void("vkDestroyDevice", device, nullptr);
        return false;
    }

    H pool = 0;
    PoolInfo pi{39, nullptr, 2, 0};  // RESET_COMMAND_BUFFER_BIT
    if (call_rc("vkCreateCommandPool", device, &pi, nullptr, &pool) != 0) return false;
    Handle cmds[3] = {};
    CmdAlloc ca{40, nullptr, pool, 0, 3};
    if (call_rc("vkAllocateCommandBuffers", device, &ca, cmds) != 0) return false;

    SemInfo semi{9, nullptr, 0};
    FenceInfo fi{8, nullptr, 0};
    H acq[2] = {}, ren[2] = {}, fen[2] = {};
    for (int i = 0; i < 2; ++i) {
        if (call_rc("vkCreateSemaphore", device, &semi, nullptr, &acq[i]) != 0 ||
            call_rc("vkCreateSemaphore", device, &semi, nullptr, &ren[i]) != 0 ||
            call_rc("vkCreateFence", device, &fi, nullptr, &fen[i]) != 0) {
            return false;
        }
    }

    if (full_suite) {
        set_client_size(hwnd, 320, 240);
        show_bool("extent 320x240", check_extent(gpu, surface, hwnd));

        // Guard: imageArrayLayers > 1 must fail.
        H bad_sw = 0;
        SwapchainInfo bad_sci{1000001000u, nullptr, 0, surface, 2, kFmtBgra, 0, {320, 240}, 2, 0x13, 0, 0, nullptr, 1, 1, 2, 1, 0};
        show_bool("reject layers>1", call_rc("vkCreateSwapchainKHR", device, &bad_sci, nullptr, &bad_sw) != 0 && bad_sw == 0);

        // 1. Pre-recorded reused CBs (6 frames, double-buffered, PRESENT_SRC_KHR)
        SwPack sw{};
        bool ok = create_sw_pack(device, surface, 0, kFmtBgra, 320, 240, kLayoutPresent, sw);
        show_rc("swapchain init", ok ? 0 : -1);
        if (!ok) return false;

        // Guard: vkDestroyImage is void — call via call_void and verify the swapchain-owned image
        // stays alive (non-zero memory requirements + fresh ImageView succeeds + rendering below succeeds).
        const bool destroy_called = call_void("vkDestroyImage", device, sw.imgs[0], nullptr);
        MemReqs mr{};
        const bool mr_called = call_void("vkGetImageMemoryRequirements", device, sw.imgs[0], &mr);
        H probe_view = 0;
        ViewInfo pvi{15, nullptr, 0, sw.imgs[0], 1, kFmtBgra, {}, 1, 0, 1, 0, 1};
        const bool view_ok = call_rc("vkCreateImageView", device, &pvi, nullptr, &probe_view) == 0 && probe_view != 0;
        if (probe_view) call_void("vkDestroyImageView", device, probe_view, nullptr);
        show_bool("swapchain img kept", destroy_called && mr_called && mr.size > 0 && mr.memory_type_bits != 0 && view_ok);

        // Guard: waitSemaphoreCount > 1 must fail cleanly with VK_ERROR_FEATURE_NOT_PRESENT (-8).
        H two_sems[2] = {ren[0], ren[1]};
        uint32_t zero_idx = 0;
        int p_res = 0;
        PresentInfo bad_pi{1000001001u, nullptr, 2, two_sems, 1, &sw.sw, &zero_idx, &p_res};
        show_bool("reject multi-wait-sem", call_rc("vkQueuePresentKHR", queue, &bad_pi) == -8 && p_res == -8);

        const float pal[2][4] = {{1.0f, 0.1f, 0.1f, 1.0f}, {0.1f, 0.9f, 0.9f, 1.0f}};
        for (uint32_t i = 0; i < sw.count && i < 2; ++i) {
            BeginInfo bi{42, nullptr, 0, nullptr};  // reusable (no ONE_TIME_SUBMIT)
            ok = ok && call_rc("vkBeginCommandBuffer", cmds[i], &bi) == 0;
            PassBegin pb{43, nullptr, sw.pass, sw.fbs[i], {0, 0, sw.w, sw.h}, 1, pal[i]};
            ok = ok && call_void("vkCmdBeginRenderPass", cmds[i], &pb, 0u);
            ok = ok && call_void("vkCmdEndRenderPass", cmds[i]);
            ok = ok && call_rc("vkEndCommandBuffer", cmds[i]) == 0;
        }
        for (int f = 0; f < 6 && ok; ++f) {
            uint32_t idx = 0;
            int s = f & 1;
            ok = ok && call_rc("vkAcquireNextImageKHR", device, sw.sw, uint64_t{5000000000}, acq[s], H{0}, &idx) == 0;
            ok = ok && idx < 2 && submit_and_present(device, queue, cmds[idx], fen[s], acq[s], ren[s], sw.sw, idx);
            pump(120);
        }
        show_rc("multiframe reuse", ok ? 0 : -1);

        // 2. Abandoned unsubmitted CB must NOT corrupt image layout tracking.
        BeginInfo ubi{42, nullptr, 1, nullptr};
        ok = ok && call_rc("vkBeginCommandBuffer", cmds[2], &ubi) == 0;
        ImageBarrier bad_b{45, nullptr, 0, 0, kLayoutUndefined, kLayoutGeneral, 0xFFFFFFFFu, 0xFFFFFFFFu,
                           sw.imgs[0], 1, 0, 1, 0, 1};
        ok = ok && call_void("vkCmdPipelineBarrier", cmds[2], 1u, 1u, 0u, 0u, nullptr, 0u, nullptr, 1u, &bad_b);
        ok = ok && call_rc("vkEndCommandBuffer", cmds[2]) == 0;
        // Intentionally do NOT submit cmds[2]; submit valid cmds[idx] instead.
        for (int f = 0; f < 2 && ok; ++f) {
            uint32_t idx = 0;
            int s = f & 1;
            ok = ok && call_rc("vkAcquireNextImageKHR", device, sw.sw, uint64_t{5000000000}, acq[s], H{0}, &idx) == 0;
            ok = ok && idx < 2 && submit_and_present(device, queue, cmds[idx], fen[s], acq[s], ren[s], sw.sw, idx);
        }
        show_rc("abandoned cb safe", ok ? 0 : -1);
        destroy_sw_pack(device, sw);

        // 3. ResetCommandPool + re-recorded CBs (explicit barrier & COLOR_ATTACHMENT_OPTIMAL restore_layout)
        if (call_rc("vkDeviceWaitIdle", device) != 0) ok = false;
        show_rc("pool reset", call_rc("vkResetCommandPool", device, pool, 0u));

        ok = ok && create_sw_pack(device, surface, 0, kFmtBgra, 320, 240, kLayoutColorAtt, sw);
        for (int f = 0; f < 6 && ok; ++f) {
            uint32_t idx = 0;
            int s = f & 1;
            const bool add_barrier = (f < 3);
            const float c[4] = {add_barrier ? 0.9f : 0.2f, 0.7f, add_barrier ? 0.1f : 0.95f, 1.0f};
            ok = ok && call_rc("vkAcquireNextImageKHR", device, sw.sw, uint64_t{5000000000}, acq[s], H{0}, &idx) == 0;
            BeginInfo bi{42, nullptr, 1, nullptr};
            ok = ok && call_rc("vkBeginCommandBuffer", cmds[s], &bi) == 0;
            PassBegin pb{43, nullptr, sw.pass, sw.fbs[idx], {0, 0, sw.w, sw.h}, 1, c};
            ok = ok && call_void("vkCmdBeginRenderPass", cmds[s], &pb, 0u);
            ok = ok && call_void("vkCmdEndRenderPass", cmds[s]);
            if (add_barrier) {
                ImageBarrier b{45, nullptr, kAccColorWrite, kAccTransferRead, kLayoutColorAtt, kLayoutPresent,
                               0xFFFFFFFFu, 0xFFFFFFFFu, sw.imgs[idx], 1, 0, 1, 0, 1};
                ok = ok && call_void("vkCmdPipelineBarrier", cmds[s], kStageColorOut, kStageTransfer, 0u, 0u, nullptr, 0u, nullptr, 1u, &b);
            }
            ok = ok && call_rc("vkEndCommandBuffer", cmds[s]) == 0;
            ok = ok && submit_and_present(device, queue, cmds[s], fen[s], acq[s], ren[s], sw.sw, idx);
            pump(120);
        }
        show_rc("rerecord+restore", ok ? 0 : -1);

        // 4. Repeated overlapping resize stress (6 steps, alternating BGRA / RGBA + same-size recreate)
        struct Step { uint32_t w, h, fmt; float r, g, b; };
        const Step steps[] = {
            {480, 320, kFmtBgra, 0.1f, 0.9f, 0.2f},
            {200, 160, kFmtRgba, 0.95f, 0.5f, 0.1f},
            {640, 360, kFmtBgra, 0.6f, 0.2f, 0.95f},
            {640, 360, kFmtRgba, 0.95f, 0.2f, 0.6f},
            {300, 200, kFmtBgra, 0.2f, 0.8f, 0.95f},
            {420, 280, kFmtRgba, 0.95f, 0.9f, 0.1f},
        };
        bool extent_ok = true;
        bool resize_ok = ok;
        for (int i = 0; i < 6 && resize_ok; ++i) {
            const Step& st = steps[i];
            set_client_size(hwnd, static_cast<int>(st.w), static_cast<int>(st.h));
            extent_ok = extent_ok && check_extent(gpu, surface, hwnd);
            SwPack next{};
            if (!create_sw_pack(device, surface, sw.sw, st.fmt, st.w, st.h, kLayoutPresent, next)) {
                resize_ok = false;
                break;
            }
            uint32_t idx = 0;
            int s = i & 1;
            const float c[4] = {st.r, st.g, st.b, 1.0f};
            resize_ok = resize_ok && call_rc("vkAcquireNextImageKHR", device, next.sw, uint64_t{5000000000}, acq[s], H{0}, &idx) == 0;
            BeginInfo bi{42, nullptr, 1, nullptr};
            resize_ok = resize_ok && call_rc("vkBeginCommandBuffer", cmds[s], &bi) == 0;
            PassBegin pb{43, nullptr, next.pass, next.fbs[idx], {0, 0, next.w, next.h}, 1, c};
            resize_ok = resize_ok && call_void("vkCmdBeginRenderPass", cmds[s], &pb, 0u);
            resize_ok = resize_ok && call_void("vkCmdEndRenderPass", cmds[s]);
            resize_ok = resize_ok && call_rc("vkEndCommandBuffer", cmds[s]) == 0;
            resize_ok = resize_ok && submit_and_present(device, queue, cmds[s], fen[s], acq[s], ren[s], next.sw, idx);
            destroy_sw_pack(device, sw);
            sw = next;
            pump(500);
        }
        destroy_sw_pack(device, sw);
        show_bool("resize extents", extent_ok);
        show_rc("resize stress", resize_ok ? 0 : -1);
    } else {
        // Second clean lifecycle cycle after full teardown.
        set_client_size(hwnd, 240, 180);
        SwPack sw{};
        bool ok = create_sw_pack(device, surface, 0, kFmtBgra, 240, 180, kLayoutPresent, sw);
        uint32_t idx = 0;
        const float blue[4] = {0.1f, 0.3f, 1.0f, 1.0f};
        ok = ok && call_rc("vkAcquireNextImageKHR", device, sw.sw, uint64_t{5000000000}, acq[0], H{0}, &idx) == 0;
        BeginInfo bi{42, nullptr, 1, nullptr};
        ok = ok && call_rc("vkBeginCommandBuffer", cmds[0], &bi) == 0;
        PassBegin pb{43, nullptr, sw.pass, sw.fbs[idx], {0, 0, sw.w, sw.h}, 1, blue};
        ok = ok && call_void("vkCmdBeginRenderPass", cmds[0], &pb, 0u);
        ok = ok && call_void("vkCmdEndRenderPass", cmds[0]);
        ok = ok && call_rc("vkEndCommandBuffer", cmds[0]) == 0;
        ok = ok && submit_and_present(device, queue, cmds[0], fen[0], acq[0], ren[0], sw.sw, idx);
        pump(700);
        destroy_sw_pack(device, sw);
        show_rc("second cycle", ok ? 0 : -1);
    }

    if (call_rc("vkDeviceWaitIdle", device) != 0) g_failed = true;
    call_void("vkFreeCommandBuffers", device, pool, 3u, cmds);
    for (int i = 0; i < 2; ++i) {
        call_void("vkDestroyFence", device, fen[i], nullptr);
        call_void("vkDestroySemaphore", device, ren[i], nullptr);
        call_void("vkDestroySemaphore", device, acq[i], nullptr);
    }
    call_void("vkDestroyCommandPool", device, pool, nullptr);
    call_void("vkDestroyDevice", device, nullptr);
    (void)instance;
    return !g_failed;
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

    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PntVkSyncTest";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"pntvk 1B", WS_OVERLAPPEDWINDOW, 30, 30, 320, 240, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return std::puts("no window"), 2;
    ShowWindow(hwnd, SW_SHOW);

    for (int cycle = 0; cycle < 2; ++cycle) {
        Handle instance = nullptr, gpus[8] = {};
        uint32_t n = 8;
        if (call_rc("vkCreateInstance", nullptr, nullptr, &instance) ||
            call_rc("vkEnumeratePhysicalDevices", instance, &n, gpus) || !n) {
            DestroyWindow(hwnd);
            std::puts("gpu: none");
            return 0;
        }
        Win32SurfaceInfo si{1000009000u, nullptr, 0, wc.hInstance, hwnd};
        H surface = 0;
        if (call_rc("vkCreateWin32SurfaceKHR", instance, &si, nullptr, &surface) != 0) {
            call_void("vkDestroyInstance", instance, nullptr);
            DestroyWindow(hwnd);
            return std::puts("surface fail"), 3;
        }
        const bool ok = run_cycle(instance, gpus[0], hwnd, surface, cycle == 0);
        call_void("vkDestroySurfaceKHR", instance, surface, nullptr);
        call_void("vkDestroyInstance", instance, nullptr);
        if (!ok) {
            DestroyWindow(hwnd);
            return std::puts("cycle fail"), 4;
        }
    }

    DestroyWindow(hwnd);
    if (g_failed) return std::puts("fail"), 1;
    std::puts("done");
    return 0;
}
