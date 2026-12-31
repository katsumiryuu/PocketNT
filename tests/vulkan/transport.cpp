// Exercise the actual ICD and daemon over a serialized SOCK_SEQPACKET connection.
// Android's KMT transport is the only part replaced here.
#include <sys/socket.h>
#include <unistd.h>
#include "../../driver/common/vk_turn_lock.hpp"
#include "../../driver/vulkan/icd_dll.cpp"

extern void serve_test_daemon(int sock);
namespace {
struct Channel {
    int fd[2]{};
    pntvk::TurnLock lock;
    std::thread thread;
    alignas(64) unsigned char header[pntvk::kHeaderBytes]{};
    Channel() {
        if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fd)) std::abort();
        thread = std::thread(serve_test_daemon, fd[1]);
    }
    ~Channel() {
        close(fd[0]);
        thread.join();
        close(fd[1]);
    }
};
Channel* connection;
LONG escape_test(const KmtEscape* k) {
    using namespace pntvk;
    auto& ch = *connection;
    std::lock_guard guard(ch.lock);
    auto& e = *static_cast<Escape*>(k->data);
    if (e.op == Escape::Connect) {
        e.p = reinterpret_cast<uintptr_t>(ch.header);
        e.a = kProtocolVersion;
        return 0;
    }
    if (e.op != Escape::Query) return -1;
    auto& q = *reinterpret_cast<QueryBuffer*>(e.p);
    ControlHeader h{ControlKind::Query, q.op, q.in_size, 0, 0};
    std::vector<u8> data(sizeof(h) + q.in_size);
    std::memcpy(data.data(), &h, sizeof(h));
    if (q.in_size) std::memcpy(data.data() + sizeof(h), reinterpret_cast<void*>(q.in_ptr), q.in_size);
    if (send(ch.fd[0], data.data(), data.size(), MSG_NOSIGNAL) != ssize_t(data.size())) return -1;
    data.resize(sizeof(ControlReply) + q.out_size);
    ssize_t n = recv(ch.fd[0], data.data(), data.size(), 0);
    ControlReply result{};
    if (n < ssize_t(sizeof(result))) return -1;
    std::memcpy(&result, data.data(), sizeof(result));
    if (result.status || result.size + sizeof(result) != size_t(n)) return -1;
    if (result.size) std::memcpy(reinterpret_cast<void*>(q.out_ptr), data.data() + sizeof(result), result.size);
    q.bytes_written = result.size;
    return 0;
}
}
extern "C" void* test_lookup(const char* name) {
    g_escape_fn = escape_test;
    return reinterpret_cast<void*>(lookup_proc(name));
}


// Tear the driver down before process-wide Vulkan layer destructors run.
int guest_test();
int main() {
    Channel channel;
    connection = &channel;
    return guest_test();
}
