// Tiny JNI bridge (libpntbuf.so) for receiving AHardwareBuffer handles from pntgpu
// over an abstract Unix domain socket with zero CPU copies.
#include <android/hardware_buffer.h>
#include <android/hardware_buffer_jni.h>
#include <jni.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "../../driver/common/protocol.hpp"

namespace {

bool recv_all(int fd, void* out, size_t len) {
    auto* p = static_cast<uint8_t*>(out);
    while (len) {
        ssize_t n = recv(fd, p, len, MSG_WAITALL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        p += n;
        len -= size_t(n);
    }
    return true;
}

}  // namespace

extern "C" JNIEXPORT jint JNICALL
Java_com_pocketnt_app_ZeroCopy_listen(JNIEnv* env, jclass, jstring name) {
    if (!name) return -1;
    const char* s = env->GetStringUTFChars(name, nullptr);
    if (!s) return -1;
    const size_t nlen = strlen(s);
    int fd = -1;
    if (nlen > 0 && nlen + 2 <= sizeof(sockaddr_un::sun_path)) {
        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd >= 0) {
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            addr.sun_path[0] = '\0';
            memcpy(addr.sun_path + 1, s, nlen);
            const socklen_t alen = socklen_t(offsetof(sockaddr_un, sun_path) + 1 + nlen);
            if (bind(fd, reinterpret_cast<sockaddr*>(&addr), alen) != 0 || listen(fd, 4) != 0) {
                close(fd);
                fd = -1;
            }
        }
    }
    env->ReleaseStringUTFChars(name, s);
    return fd;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_pocketnt_app_ZeroCopy_accept(JNIEnv*, jclass, jint server_fd) {
    if (server_fd < 0) return -1;
    for (;;) {
        int c = accept4(server_fd, nullptr, nullptr, SOCK_CLOEXEC);
        if (c >= 0) return c;
        if (errno == EINTR) continue;
        return -1;
    }
}

extern "C" JNIEXPORT jint JNICALL
Java_com_pocketnt_app_ZeroCopy_recvMsg(JNIEnv* env, jclass, jint fd, jintArray out5) {
    if (fd < 0 || !out5 || env->GetArrayLength(out5) < 5) return 0;
    gpu::ZcMsg msg{};
    if (!recv_all(fd, &msg, sizeof msg) || msg.magic != gpu::ZcMsg::kMagic) return 0;
    jint vals[5] = {jint(msg.kind), jint(msg.slot), jint(msg.width), jint(msg.height), jint(msg.gen)};
    env->SetIntArrayRegion(out5, 0, 5, vals);
    return 1;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_pocketnt_app_ZeroCopy_recvBuffer(JNIEnv* env, jclass, jint fd) {
    if (fd < 0) return nullptr;
    AHardwareBuffer* ahb = nullptr;
    if (AHardwareBuffer_recvHandleFromUnixSocket(fd, &ahb) != 0 || !ahb) return nullptr;
    jobject hw = AHardwareBuffer_toHardwareBuffer(env, ahb);
    AHardwareBuffer_release(ahb);
    return hw;
}

extern "C" JNIEXPORT void JNICALL
Java_com_pocketnt_app_ZeroCopy_sendPair(JNIEnv*, jclass, jint fd, jint kind, jint arg) {
    if (fd < 0) return;
    uint8_t pair[2] = {uint8_t(kind & 0xFF), uint8_t(arg & 0xFF)};
    size_t sent = 0;
    while (sent < 2) {
        ssize_t n = send(fd, pair + sent, 2 - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        sent += size_t(n);
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_pocketnt_app_ZeroCopy_closeFd(JNIEnv*, jclass, jint fd) {
    if (fd < 0) return;
    shutdown(fd, SHUT_RDWR);
    close(fd);
}
