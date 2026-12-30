#define main pntvk_main
#include "../../driver/vulkan/main.cpp"
#undef main
void serve_test_daemon(int sock) {
    VulkanDaemon daemon;
    if (!daemon.init(false)) std::abort();
    for (;;) {
        pollfd p{sock, POLLIN, 0};
        if (poll(&p, 1, -1) <= 0 || serve_control_once(sock, daemon) < 0) break;
    }
    vkDestroyInstance(daemon.instance, nullptr);
}
