// Between a Windows Vulkan ICD (driver/vulkan) and the Android Vulkan daemon (pntvk):
// spawns the daemon, maps the shared memfd command ring, multiplexes synchronous queries and
// dma_buf/memory FD passing over SOCK_SEQPACKET, provides futex wake/wait synchronization, and
// supports clean shutdown / daemon-loss recovery.
#include "vulkan.hpp"
#include "../../../driver/common/vk_turn_lock.hpp"

#include <fcntl.h>
#include <linux/futex.h>
#include <linux/memfd.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "../boot.hpp"
#include "../log.hpp"
#include "../spawn.hpp"
#include "../vm.hpp"
#include "draw.hpp"
#include "gpu.hpp"
#include "window.hpp"

namespace pn::win32k {

using namespace ::pntvk;

namespace {

struct SwapchainFb {
    u64 device = 0;
    u64 hwnd = 0;
    u32 width = 0;
    u32 height = 0;
    u32 format = 0;
    u32 stride = 0;
    u64 map_bytes = 0;
    bool rgba = false;
    int fd = -1;
    void* ptr = nullptr;

    ~SwapchainFb() {
        if (ptr && ptr != MAP_FAILED) munmap(ptr, static_cast<size_t>(map_bytes));
        if (fd >= 0) ::close(fd);
    }
};

pntvk::TurnLock g_vk_mu;
int g_vk_sock = -1;
Header* g_vk_header = nullptr;
u64 g_vk_ring_at = 0;
std::map<u64, std::shared_ptr<SwapchainFb>> g_vk_swapchains;

bool vulkan_present_enabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("POCKETNT_VK_PRESENT");
        return !v || std::strcmp(v, "0") != 0;
    }();
    return enabled;
}

bool is_rgba_format(u32 fmt) {
    return fmt == 37u || fmt == 43u;  // VK_FORMAT_R8G8B8A8_UNORM / SRGB
}

void wake_all_locked(volatile u32* word) {
    if (word) syscall(SYS_futex, word, FUTEX_WAKE, INT32_MAX, nullptr, nullptr, 0);
}

void mark_lost_locked() {
    g_vk_swapchains.clear();
    if (g_vk_header) {
        __atomic_store_n(&g_vk_header->lost, 1u, __ATOMIC_RELEASE);
        wake_all_locked(&g_vk_header->ready);
        wake_all_locked(&g_vk_header->completed);
        wake_all_locked(&g_vk_header->sleeping);
    }
    if (g_vk_sock >= 0) {
        ::close(g_vk_sock);
        g_vk_sock = -1;
    }
}

bool wait_vk_word(volatile u32* word, u32 seen, u32 ms) {
    timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += ms / 1000;
    until.tv_nsec += long(ms % 1000) * 1000000;
    if (until.tv_nsec >= 1000000000) {
        until.tv_nsec -= 1000000000;
        ++until.tv_sec;
    }
    while (__atomic_load_n(word, __ATOMIC_ACQUIRE) == seen) {
        long r = syscall(SYS_futex, word, FUTEX_WAIT_BITSET, seen, &until, nullptr, FUTEX_BITSET_MATCH_ANY);
        if (r < 0 && errno == ETIMEDOUT) return __atomic_load_n(word, __ATOMIC_ACQUIRE) != seen;
    }
    return true;
}

bool sock_dead(int fd) {
    if (fd < 0) return true;
    pollfd p{fd, 0, 0};
    return poll(&p, 1, 0) > 0 && (p.revents & (POLLHUP | POLLERR | POLLNVAL));
}

NTSTATUS vk_connect(Escape& e) {
    std::lock_guard lk(g_vk_mu);
    if (g_vk_header && (__atomic_load_n(&g_vk_header->lost, __ATOMIC_ACQUIRE) || sock_dead(g_vk_sock))) {
        mark_lost_locked();
        g_vk_header = nullptr;
        g_vk_ring_at = 0;
    }
    if (!g_vk_header) {
        if (!vulkan_available()) return st::NOT_SUPPORTED;
        int mem = static_cast<int>(syscall(SYS_memfd_create, "pntvk", MFD_CLOEXEC));
        if (mem < 0 || ftruncate(mem, kHeaderBytes + kRingSize) != 0) {
            if (mem >= 0) ::close(mem);
            return st::NO_MEMORY;
        }
        u64 base = 0;
        NTSTATUS s = AddressSpace::get().map_view(base, kHeaderBytes + kRingSize, MEM_MAPPED, PAGE_READWRITE, mem, 0, true, nullptr);
        if (!nt_success(s)) {
            ::close(mem);
            return s;
        }
        int sv[2];
        if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) {
            ::close(mem);
            return st::INSUFFICIENT_RESOURCES;
        }
        const timeval patience{10, 0};  // a daemon that hangs is one that is lost
        setsockopt(sv[0], SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
        int pid = spawn_vulkan({sv[1], mem, log_fd()});
        ::close(sv[1]);
        ::close(mem);
        if (pid < 0) {
            ::close(sv[0]);
            return st::UNSUCCESSFUL;
        }
        PN_INFO("[vulkan] daemon started, process %d", pid);
        g_vk_sock = sv[0];
        g_vk_ring_at = base;
        g_vk_header = reinterpret_cast<Header*>(base);
    }
    if (!wait_vk_word(&g_vk_header->ready, 0, 5000) || __atomic_load_n(&g_vk_header->lost, __ATOMIC_ACQUIRE)) {
        logf("[vulkan] daemon did not start");
        mark_lost_locked();
        return st::UNSUCCESSFUL;
    }
    if (g_vk_header->version != kProtocolVersion) {
        logf("[vulkan] daemon speaks version %u, not %u", g_vk_header->version, kProtocolVersion);
        mark_lost_locked();
        return st::NOT_SUPPORTED;
    }
    e.a = g_vk_header->version;
    e.b = g_vk_header->api_version;
    e.p = g_vk_ring_at;
    return st::SUCCESS;
}

NTSTATUS vk_query_info(Escape& e) {
    std::lock_guard lk(g_vk_mu);
    if (!g_vk_header) return st::INVALID_PARAMETER;
    if (sock_dead(g_vk_sock)) mark_lost_locked();
    e.a = g_vk_header->version;
    e.b = g_vk_header->api_version;
    e.p = g_vk_header->lost ? 0 : g_vk_ring_at;
    return g_vk_header->lost ? st::UNSUCCESSFUL : st::SUCCESS;
}

NTSTATUS vk_map_memory_fd(Escape& e) {
    std::lock_guard lk(g_vk_mu);
    const u64 size = e.p;
    if (g_vk_sock < 0 || !size || size > kMaxMemoryMapBytes || (size & 0xFFFull) != 0) return st::INVALID_PARAMETER;
    ControlHeader req{ControlKind::MapMemoryFd, e.a, 0, e.b, size};
    if (send(g_vk_sock, &req, sizeof req, MSG_NOSIGNAL) != sizeof req) {
        mark_lost_locked();
        return st::UNSUCCESSFUL;
    }
    u32 id = 0;
    std::vector<int> fds;
    if (recv_fds(g_vk_sock, &id, sizeof id, fds) != sizeof id || !id || fds.size() != 1) {
        for (int fd : fds) ::close(fd);
        if (sock_dead(g_vk_sock)) mark_lost_locked();
        return st::NO_MEMORY;
    }
    u64 base = 0;
    NTSTATUS s = AddressSpace::get().map_view(base, size, MEM_MAPPED, PAGE_READWRITE, fds[0], 0, true, nullptr);
    ::close(fds[0]);
    if (!nt_success(s)) return s;
    e.b = id;
    e.p = base;
    gpu_stats_add_memory(current_pid(), size, 0, size);
    return st::SUCCESS;
}

bool fetch_swapchain_fb_locked(u64 device, u64 swapchain) {
    if (g_vk_sock < 0 || !device || !swapchain) return false;
    struct {
        ControlHeader hdr;
        GetSwapchainImagesReq req;
    } msg{{ControlKind::SwapchainBuffer, 0, sizeof(GetSwapchainImagesReq), 0, 0}, {device, swapchain}};
    static_assert(sizeof(msg) == sizeof(ControlHeader) + sizeof(GetSwapchainImagesReq));
    if (send(g_vk_sock, &msg, sizeof(msg), MSG_NOSIGNAL) != static_cast<ssize_t>(sizeof(msg))) {
        mark_lost_locked();
        return false;
    }
    SwapchainBufferInfo info{};
    std::vector<int> fds;
    const ssize_t got = recv_fds(g_vk_sock, &info, sizeof(info), fds);
    if (got != static_cast<ssize_t>(sizeof(info)) || fds.size() != 1 || !info.width || !info.height ||
        info.stride < info.width * 4u || !info.bytes || info.bytes > kMaxSwapchainFrameBytes ||
        static_cast<u64>(info.bytes) < static_cast<u64>(info.stride) * info.height) {
        for (int fd : fds) ::close(fd);
        if (sock_dead(g_vk_sock)) mark_lost_locked();
        return false;
    }
    const u64 map_bytes = (static_cast<u64>(info.bytes) + 4095ull) & ~4095ull;
    void* ptr = mmap(nullptr, static_cast<size_t>(map_bytes), PROT_READ, MAP_SHARED, fds[0], 0);
    if (ptr == MAP_FAILED) {
        ::close(fds[0]);
        return false;
    }
    auto fb = std::make_shared<SwapchainFb>();
    fb->device = device;
    fb->hwnd = info.hwnd;
    fb->width = info.width;
    fb->height = info.height;
    fb->format = info.format;
    fb->stride = info.stride;
    fb->map_bytes = map_bytes;
    fb->rgba = is_rgba_format(info.format);
    fb->fd = fds[0];
    fb->ptr = ptr;
    g_vk_swapchains[swapchain] = std::move(fb);
    return true;
}

void present_to_window(const SwapchainFb& fb) {
    if (!fb.hwnd || !fb.ptr || !fb.width || !fb.height) return;
    UserGuard lock;
    Window* w = window(fb.hwnd);
    if (!w || w->dead || w->destroying) return;
    Window* top = w->top();
    if (!top || (top->style() & WS_MINIMIZE)) return;
    const Rect client = w->client();
    if (client.empty()) return;

    Bitmap frame;
    frame.width = static_cast<i32>(fb.width);
    frame.height = static_cast<i32>(fb.height);
    frame.dib_bits = reinterpret_cast<u64>(fb.ptr);
    frame.dib_stride = fb.stride;
    const Rect from{0, 0, frame.width, frame.height};
    const Rect to{0, 0, client.width(), client.height()};
    const u64 h = window_dc(w, false);
    if (auto d = dc_get(h)) put_frame(*d, to, frame, from, fb.rgba);
    release_dc(h);
}

NTSTATUS vk_query(Escape& e) {
    if (!e.p) return st::INVALID_PARAMETER;
    auto* qb = gp<QueryBuffer>(e.p);
    if (qb->in_size > kMaxQueryBytes || qb->out_size > kMaxQueryBytes) return st::BUFFER_OVERFLOW;
    if (qb->in_size && !qb->in_ptr) return st::INVALID_PARAMETER;
    if (qb->out_size && !qb->out_ptr) return st::INVALID_PARAMETER;

    const Op op = static_cast<Op>(qb->op);
    std::vector<u8> send_buf(sizeof(ControlHeader) + qb->in_size);
    ControlHeader hdr{ControlKind::Query, qb->op, qb->in_size, e.a, 0};
    std::memcpy(send_buf.data(), &hdr, sizeof(hdr));
    if (qb->in_size) std::memcpy(send_buf.data() + sizeof(hdr), gp<const void>(qb->in_ptr), qb->in_size);

    std::shared_ptr<SwapchainFb> to_present;
    NTSTATUS status = st::SUCCESS;
    {
        std::lock_guard lk(g_vk_mu);
        if (g_vk_sock < 0 || sock_dead(g_vk_sock)) {
            mark_lost_locked();
            return st::UNSUCCESSFUL;
        }
        if (send(g_vk_sock, send_buf.data(), send_buf.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(send_buf.size())) {
            mark_lost_locked();
            return st::UNSUCCESSFUL;
        }

        std::vector<u8> recv_buf(sizeof(ControlReply) + qb->out_size);
        ssize_t got = -1;
        do {
            got = recv(g_vk_sock, recv_buf.data(), recv_buf.size(), 0);
        } while (got < 0 && errno == EINTR);
        if (got < static_cast<ssize_t>(sizeof(ControlReply))) {
            mark_lost_locked();
            return st::UNSUCCESSFUL;
        }

        ControlReply reply{};
        std::memcpy(&reply, recv_buf.data(), sizeof(reply));
        if (reply.status < 0) {
            qb->bytes_written = 0;
            return st::UNSUCCESSFUL;
        }
        const u32 avail = static_cast<u32>(got - static_cast<ssize_t>(sizeof(ControlReply)));
        if (reply.size > avail || reply.size > qb->out_size) {
            qb->bytes_written = 0;
            return st::BUFFER_OVERFLOW;
        }
        if (reply.size) std::memcpy(gp<void>(qb->out_ptr), recv_buf.data() + sizeof(ControlReply), reply.size);
        qb->bytes_written = reply.size;

        if (op == Op::CreateSwapchain && qb->in_size >= sizeof(CreateSwapchainReq) && reply.size >= sizeof(u64) &&
            vulkan_present_enabled()) {
            CreateSwapchainReq req{};
            u64 sw_handle = 0;
            std::memcpy(&req, send_buf.data() + sizeof(ControlHeader), sizeof(req));
            std::memcpy(&sw_handle, recv_buf.data() + sizeof(ControlReply), sizeof(sw_handle));
            if (sw_handle && !fetch_swapchain_fb_locked(req.device, sw_handle)) {
                logf("[vulkan] failed to map swapchain present buffer (%ux%u)", req.width, req.height);
                // Clean up the daemon swapchain so callers don't leak it on failure.
                if (g_vk_sock >= 0) {
                    struct {
                        ControlHeader hdr;
                        DestroyResourceReq req;
                    } dmsg{{ControlKind::Query, static_cast<u32>(Op::DestroySwapchain), sizeof(DestroyResourceReq), 0, 0},
                           {req.device, sw_handle}};
                    if (send(g_vk_sock, &dmsg, sizeof(dmsg), MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof(dmsg))) {
                        ControlReply dreply{};
                        ssize_t dg = -1;
                        do {
                            dg = recv(g_vk_sock, &dreply, sizeof(dreply), 0);
                        } while (dg < 0 && errno == EINTR);
                        if (dg < static_cast<ssize_t>(sizeof(dreply))) mark_lost_locked();
                    } else {
                        mark_lost_locked();
                    }
                }
                qb->bytes_written = 0;
                return st::UNSUCCESSFUL;
            }
        } else if (op == Op::DestroySwapchain && qb->in_size >= sizeof(DestroyResourceReq)) {
            DestroyResourceReq req{};
            std::memcpy(&req, send_buf.data() + sizeof(ControlHeader), sizeof(req));
            g_vk_swapchains.erase(req.handle);
        } else if (op == Op::DestroyDevice && qb->in_size >= sizeof(u64)) {
            u64 dev = 0;
            std::memcpy(&dev, send_buf.data() + sizeof(ControlHeader), sizeof(dev));
            for (auto it = g_vk_swapchains.begin(); it != g_vk_swapchains.end();) {
                if (it->second->device == dev) it = g_vk_swapchains.erase(it);
                else ++it;
            }
        } else if (op == Op::QueuePresent && !reply.size && qb->in_size >= sizeof(QueuePresentReq) && vulkan_present_enabled()) {
            QueuePresentReq req{};
            std::memcpy(&req, send_buf.data() + sizeof(ControlHeader), sizeof(req));
            if (auto it = g_vk_swapchains.find(req.swapchain); it != g_vk_swapchains.end()) {
                to_present = it->second;
            }
        }
    }
    if (to_present) present_to_window(*to_present);
    return status;
}

NTSTATUS vk_surface_size(Escape& e) {
    if (!e.p) return st::INVALID_PARAMETER;
    UserGuard lock;
    Window* w = window(e.p);
    if (!w || w->dead || w->destroying) return st::INVALID_PARAMETER;
    Window* top = w->top();
    if (!top || (top->style() & WS_MINIMIZE)) {
        e.a = 0;
        e.b = 0;
        return st::SUCCESS;
    }
    const Rect client = w->client();
    e.a = client.width() > 0 ? static_cast<u32>(client.width()) : 0u;
    e.b = client.height() > 0 ? static_cast<u32>(client.height()) : 0u;
    return st::SUCCESS;
}

}  // namespace

void vulkan_shutdown() {
    std::lock_guard lk(g_vk_mu);
    mark_lost_locked();
    g_vk_header = nullptr;
    g_vk_ring_at = 0;
}

NTSTATUS vulkan_escape(Escape& e) {
    if (e.op == Escape::Connect) return vk_connect(e);
    if (e.op == Escape::Disconnect) {
        vulkan_shutdown();
        return st::SUCCESS;
    }
    if (e.op == Escape::QueryInfo) return vk_query_info(e);
    if (e.op == Escape::SurfaceSize) return vk_surface_size(e);
    // Its memory stays when another thread disconnects, so what is read here once is good to the end.
    Header* header;
    {
        std::lock_guard lk(g_vk_mu);
        header = g_vk_header;
    }
    if (!header) return st::INVALID_PARAMETER;
    switch (e.op) {
    case Escape::MapMemoryFd: return vk_map_memory_fd(e);
    case Escape::Query: return vk_query(e);
    case Escape::Wake:
        syscall(SYS_futex, &header->sleeping, FUTEX_WAKE, 1, nullptr, nullptr, 0);
        return st::SUCCESS;
    case Escape::Wait: {
        __atomic_fetch_add(&header->waiting, 1, __ATOMIC_SEQ_CST);
        NTSTATUS s = st::SUCCESS;
        for (;;) {
            u32 seen = __atomic_load_n(&header->completed, __ATOMIC_ACQUIRE);
            if (__atomic_load_n(&header->lost, __ATOMIC_ACQUIRE)) {
                s = st::UNSUCCESSFUL;
                break;
            }
            if (static_cast<i32>(seen - e.a) >= 0) break;
            if (!wait_vk_word(&header->completed, seen, e.b)) {
                std::lock_guard lk(g_vk_mu);
                if (header != g_vk_header || sock_dead(g_vk_sock)) {
                    logf("[vulkan] daemon has ended");
                    if (header == g_vk_header) mark_lost_locked();
                    s = st::UNSUCCESSFUL;
                    break;
                }
                s = st::TIMEOUT;
                break;
            }
        }
        __atomic_fetch_sub(&header->waiting, 1, __ATOMIC_SEQ_CST);
        return s;
    }
    default:
        return st::INVALID_PARAMETER;
    }
}

}  // namespace pn::win32k
