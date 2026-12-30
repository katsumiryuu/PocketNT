#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <cstdio>
#include <cstring>
#include <thread>
#include <atomic>
#include <chrono>
#ifdef _WIN32
#include <windows.h>
static PFN_vkGetInstanceProcAddr lookup;
#define LOAD(f) auto f = reinterpret_cast<PFN_##f>(lookup(nullptr, #f))
#else
extern "C" void* test_lookup(const char*);
#define LOAD(f) auto f = reinterpret_cast<PFN_##f>(test_lookup(#f))
#endif
#define CHECK(x) do { if (!(x)) { std::printf("failed line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#ifndef _WIN32
int guest_test() {
#else
int main() {
#ifdef __x86_64__
    auto mod = LoadLibraryW(L"pntvk64.dll");
#else
    auto mod = LoadLibraryW(L"pntvk.dll");
#endif
    CHECK(mod);
    lookup = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(mod, "vk_icdGetInstanceProcAddr"));
    CHECK(lookup);
#endif
    LOAD(vkCreateInstance);
    LOAD(vkEnumeratePhysicalDevices);
    VkInstance instance{};
    CHECK(!vkCreateInstance(nullptr, nullptr, &instance));
    VkPhysicalDevice gpus[8]{};
    uint32_t n = 8;
    CHECK(!vkEnumeratePhysicalDevices(instance, &n, gpus) && n);
    VkPhysicalDevice pd = gpus[0];
    LOAD(vkGetPhysicalDeviceFeatures2KHR);
    LOAD(vkGetPhysicalDeviceProperties2KHR);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD(vkCreateDevice);
    LOAD(vkGetDeviceProcAddr);
    LOAD(vkDestroyDevice);
    LOAD(vkGetDeviceQueue);
    LOAD(vkCreateSemaphore);
    LOAD(vkDestroySemaphore);
    LOAD(vkGetSemaphoreCounterValueKHR);
    LOAD(vkSignalSemaphore);
    LOAD(vkWaitSemaphoresKHR);
    LOAD(vkQueueSubmit);
    LOAD(vkQueueSubmit2KHR);
    LOAD(vkQueueWaitIdle);
    LOAD(vkDeviceWaitIdle);
    LOAD(vkCreateQueryPool);
    LOAD(vkDestroyQueryPool);
    LOAD(vkResetQueryPoolEXT);
    LOAD(vkGetQueryPoolResults);
    LOAD(vkCreateCommandPool);
    LOAD(vkAllocateCommandBuffers);
    LOAD(vkBeginCommandBuffer);
    LOAD(vkEndCommandBuffer);
    LOAD(vkCmdResetQueryPool);
    LOAD(vkCmdBeginQuery);
    LOAD(vkCmdEndQuery);
    LOAD(vkCmdWriteTimestamp);
    LOAD(vkCmdWriteTimestamp2KHR);
    LOAD(vkCmdCopyQueryPoolResults);
    LOAD(vkCmdPipelineBarrier2);
    LOAD(vkCreateEvent);
    LOAD(vkGetEventStatus);
    LOAD(vkSetEvent);
    LOAD(vkResetEvent);
    LOAD(vkCmdSetEvent2KHR);
    LOAD(vkCmdWaitEvents2KHR);
    LOAD(vkCmdResetEvent2KHR);
    LOAD(vkDestroyEvent);
    LOAD(vkCreateBuffer);
    LOAD(vkCreateImage);
    LOAD(vkGetBufferMemoryRequirements);
    LOAD(vkGetImageMemoryRequirements);
    LOAD(vkGetPhysicalDeviceMemoryProperties);
    LOAD(vkAllocateMemory);
    LOAD(vkBindBufferMemory);
    LOAD(vkBindImageMemory);
    LOAD(vkMapMemory);
    LOAD(vkUnmapMemory);
    LOAD(vkDestroyInstance);

    VkPhysicalDeviceVulkanMemoryModelFeatures model{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES};
    VkPhysicalDeviceSynchronization2Features sync{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES, &model};
    VkPhysicalDeviceHostQueryResetFeatures reset{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES, &sync};
    VkPhysicalDeviceTimelineSemaphoreFeatures time{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, &reset};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &time};
    vkGetPhysicalDeviceFeatures2KHR(pd, &features);
    VkPhysicalDeviceTimelineSemaphoreProperties tp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &tp};
    vkGetPhysicalDeviceProperties2KHR(pd, &props);
    CHECK(props.properties.apiVersion == VK_API_VERSION_1_0);
    CHECK(time.timelineSemaphore && tp.maxTimelineSemaphoreValueDifference && reset.hostQueryReset && sync.synchronization2);
    VkQueueFamilyProperties families[32]{};
    uint32_t qn = 32, family = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, families);
    while (family < qn && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    CHECK(family < qn && families[family].timestampValidBits && props.properties.limits.timestampPeriod > 0);
    float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &qi};
    VkDevice dev{};
    CHECK(!vkCreateDevice(pd, &di, nullptr, &dev));
    CHECK(!vkGetDeviceProcAddr(dev, "vkQueueSubmit2KHR") && !vkGetDeviceProcAddr(dev, "vkSignalSemaphore") &&
          !vkGetDeviceProcAddr(dev, "vkResetQueryPoolEXT"));
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 3};
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    VkSemaphore pair[2]{}, binary{};
    CHECK(vkCreateSemaphore(dev, &sci, nullptr, pair) == VK_ERROR_FEATURE_NOT_PRESENT);
    vkDestroyDevice(dev, nullptr);
    VkPhysicalDeviceVulkan12Features dup{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &time};
    di.pNext = &dup;
    CHECK(vkCreateDevice(pd, &di, nullptr, &dev) == VK_ERROR_INITIALIZATION_FAILED);
    VkPhysicalDeviceVulkanMemoryModelFeatures bad{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES,
                                                  nullptr, VK_FALSE, VK_TRUE};
    di.pNext = &bad;
    CHECK(vkCreateDevice(pd, &di, nullptr, &dev) == VK_ERROR_FEATURE_NOT_PRESENT);
    const char* extensions[] = {"VK_KHR_timeline_semaphore", "VK_KHR_synchronization2",
                                "VK_EXT_host_query_reset", "VK_KHR_vulkan_memory_model"};
    di.enabledExtensionCount = model.vulkanMemoryModel ? 4 : 3;
    di.ppEnabledExtensionNames = extensions;
    VkPhysicalDeviceFeatures core{};
    core.occlusionQueryPrecise = features.features.occlusionQueryPrecise;
    core.pipelineStatisticsQuery = features.features.pipelineStatisticsQuery;
    di.pEnabledFeatures = &core;
    di.pNext = &time;
    CHECK(!vkCreateDevice(pd, &di, nullptr, &dev));
    CHECK(vkGetDeviceProcAddr(dev, "vkQueueSubmit2KHR") && vkGetDeviceProcAddr(dev, "vkWaitSemaphores") &&
          vkGetDeviceProcAddr(dev, "vkResetQueryPoolEXT"));
    VkQueue queue{};
    vkGetDeviceQueue(dev, family, 0, &queue);
    CHECK(queue);
    std::puts("feature negotiation and guards: ok");
    for (auto& s : pair) CHECK(!vkCreateSemaphore(dev, &sci, nullptr, &s));
    sci.pNext = nullptr;
    CHECK(!vkCreateSemaphore(dev, &sci, nullptr, &binary));
    uint64_t value = 0, values[] = {4, 3};
    CHECK(vkGetSemaphoreCounterValueKHR(dev, binary, &value) < 0);
    CHECK(!vkGetSemaphoreCounterValueKHR(dev, pair[0], &value) && value == 3);
    VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 2, pair, values};
    CHECK(vkWaitSemaphoresKHR(dev, &wait, 0) == VK_TIMEOUT);
    CHECK(vkWaitSemaphoresKHR(dev, &wait, 1000000) == VK_TIMEOUT);
    wait.flags = VK_SEMAPHORE_WAIT_ANY_BIT;
    CHECK(!vkWaitSemaphoresKHR(dev, &wait, 0));
    wait.flags = 0;
    VkSemaphoreSignalInfo sig{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, pair[0], 4};
    std::atomic<bool> started{false};
    VkResult waited = VK_TIMEOUT;
    std::thread worker([&] {
        started = true;
        waited = vkWaitSemaphoresKHR(dev, &wait, 2000000000ull);
    });
    while (!started) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    auto signaled = vkSignalSemaphore(dev, &sig);
    worker.join();
    CHECK(!signaled && !waited);
    CHECK(vkSignalSemaphore(dev, &sig) < 0);
    std::puts("timeline timeout, wait-any and cross-thread signal: ok");

    VkPipelineStageFlags stages[2] = {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    uint64_t next[] = {5, 5};
    VkTimelineSemaphoreSubmitInfo ti{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, 2, values, 2, next};
    VkSubmitInfo old{VK_STRUCTURE_TYPE_SUBMIT_INFO, &ti, 2, pair, stages, 0, nullptr, 2, pair};
    ti.waitSemaphoreValueCount = 1;
    CHECK(vkQueueSubmit(queue, 1, &old, {}) < 0);
    ti.waitSemaphoreValueCount = 2;
    CHECK(!vkQueueSubmit(queue, 1, &old, {}));
    wait.pValues = next;
    CHECK(!vkWaitSemaphoresKHR(dev, &wait, 2000000000ull));
    VkSubmitInfo mixed[2] = {
        {VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 0, nullptr, 1, &binary},
        {VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 1, &binary, stages}
    };
    CHECK(!vkQueueSubmit(queue, 2, mixed, {}));
    CHECK(!vkQueueWaitIdle(queue));
    std::puts("legacy timeline array submit: ok");

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, family};
    VkCommandPool pool{};
    CHECK(!vkCreateCommandPool(dev, &pci, nullptr, &pool));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 3};
    VkCommandBuffer cmds[3]{};
    CHECK(!vkAllocateCommandBuffers(dev, &ai, cmds));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkQueryPoolCreateInfo qc{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, 2};
    VkQueryPool ts{}, occ{}, stats{};
    CHECK(!vkCreateQueryPool(dev, &qc, nullptr, &ts));
    VkDevice foreign{};
    CHECK(!vkCreateDevice(pd, &di, nullptr, &foreign));
    CHECK(vkGetSemaphoreCounterValueKHR(foreign, pair[0], &value) < 0);
    CHECK(vkGetQueryPoolResults(foreign, ts, 0, 1, sizeof(value), &value, sizeof(value), VK_QUERY_RESULT_64_BIT) < 0);
    vkDestroyDevice(foreign, nullptr);
    qc.queryType = VK_QUERY_TYPE_OCCLUSION;
    CHECK(!vkCreateQueryPool(dev, &qc, nullptr, &occ));
    if (core.pipelineStatisticsQuery) {
        qc.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
        qc.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT |
                                VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
        CHECK(!vkCreateQueryPool(dev, &qc, nullptr, &stats));
    }
    vkResetQueryPoolEXT(dev, ts, 0, 2);
    constexpr auto flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    uint64_t data[6] = {77, 77, 77, 77, 77, 77};
    CHECK(vkGetQueryPoolResults(dev, ts, 0, 2, sizeof(data), data, 24, flags) == VK_NOT_READY);
    CHECK(data[0] == 77 && !data[1] && data[2] == 77 && data[3] == 77 && !data[4] && data[5] == 77);
    CHECK(vkGetQueryPoolResults(dev, ts, 0, 2, 8, data, 24, flags) < 0);
    CHECK(vkGetQueryPoolResults(dev, ts, 1, 2, sizeof(data), data, 24, flags) < 0);
    CHECK(vkGetQueryPoolResults(dev, ts, 0, 2, sizeof(data), data, 24, VK_QUERY_RESULT_PARTIAL_BIT) < 0);
    std::puts("query availability, stride and range guards: ok");

    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, 128, VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer buf{};
    CHECK(!vkCreateBuffer(dev, &bc, nullptr, &buf));
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
                         {8,8,1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VkImage image{};
    CHECK(!vkCreateImage(dev, &ic, nullptr, &image));
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(pd, &mem);
    VkMemoryRequirements mr{};
    VkDeviceMemory bm{}, im{};
    auto allocate = [&](VkMemoryPropertyFlags required, VkDeviceMemory* out) {
        for (uint32_t i = 0; i < mem.memoryTypeCount; ++i) {
            if (!(mr.memoryTypeBits & (1u << i)) || (mem.memoryTypes[i].propertyFlags & required) != required) continue;
            VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, i};
            return vkAllocateMemory(dev, &alloc, nullptr, out) == VK_SUCCESS;
        }
        return false;
    };
    vkGetBufferMemoryRequirements(dev, buf, &mr);
    CHECK(allocate(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &bm));
    CHECK(!vkBindBufferMemory(dev, buf, bm, 0));
    vkGetImageMemoryRequirements(dev, image, &mr);
    CHECK(allocate(0, &im));
    CHECK(!vkBindImageMemory(dev, image, im, 0));

    VkEventCreateInfo ec{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    VkEvent event{};
    CHECK(!vkCreateEvent(dev, &ec, nullptr, &event));
    CHECK(!vkSetEvent(dev, event) && vkGetEventStatus(dev, event) == VK_EVENT_SET && !vkResetEvent(dev, event));
    CHECK(!vkBeginCommandBuffer(cmds[0], &begin));
    vkCmdWriteTimestamp(cmds[0], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, ts, 0);
    vkCmdResetQueryPool(cmds[0], occ, 0, 2);
    if (stats) {
        vkCmdResetQueryPool(cmds[0], stats, 0, 2);
        vkCmdBeginQuery(cmds[0], stats, 0, 0);
        vkCmdEndQuery(cmds[0], stats, 0);
    }
    vkCmdBeginQuery(cmds[0], occ, 0, core.occlusionQueryPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    vkCmdEndQuery(cmds[0], occ, 0);
    VkMemoryBarrier2 memory[2]{};
    for (auto& m : memory) m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
    VkBufferMemoryBarrier2 buffer{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr, VK_PIPELINE_STAGE_2_NONE, 0,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, buf, 0, VK_WHOLE_SIZE};
    VkImageMemoryBarrier2 img{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, nullptr, VK_PIPELINE_STAGE_2_NONE, 0,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO, nullptr, 0, 2, memory, 1, &buffer, 1, &img};
    vkCmdPipelineBarrier2(cmds[0], &dep);
    VkDependencyInfo eventDep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO, nullptr, 0, 1, memory};
    vkCmdSetEvent2KHR(cmds[0], event, &eventDep);
    vkCmdWaitEvents2KHR(cmds[0], 1, &event, &eventDep);
    vkCmdResetEvent2KHR(cmds[0], event, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    CHECK(!vkEndCommandBuffer(cmds[0]));
    CHECK(!vkBeginCommandBuffer(cmds[1], &begin));
    vkCmdWriteTimestamp2KHR(cmds[1], VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, ts, 1);
    vkCmdCopyQueryPoolResults(cmds[1], ts, 0, 2, buf, 8, 16, flags | VK_QUERY_RESULT_WAIT_BIT);
    CHECK(!vkEndCommandBuffer(cmds[1]));
    CHECK(!vkBeginCommandBuffer(cmds[2], &begin));
    dep.pImageMemoryBarriers = nullptr;
    vkCmdPipelineBarrier2(cmds[2], &dep);
    CHECK(vkEndCommandBuffer(cmds[2]) < 0);
    std::puts("barrier2 memory, buffer, image and events: ok");
    VkSemaphoreSubmitInfo waits[2]{}, signals[2]{};
    VkCommandBufferSubmitInfo commands[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        waits[i] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, pair[i], 5, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
        signals[i] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, pair[i], 6, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
        commands[i] = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cmds[i], 1};
    }
    VkSubmitInfo2 batch[2] = {
        {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, 2, waits, 2, commands, 0, nullptr},
        {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, 0, nullptr, 0, nullptr, 2, signals}
    };
    batch[1].pSignalSemaphoreInfos = nullptr;
    CHECK(vkQueueSubmit2KHR(queue, 2, batch, {}) < 0);
    batch[1].pSignalSemaphoreInfos = signals;
    CHECK(!vkQueueSubmit2KHR(queue, 2, batch, {}));
    next[0] = next[1] = 6;
    CHECK(!vkWaitSemaphoresKHR(dev, &wait, 3000000000ull));
    CHECK(!vkQueueWaitIdle(queue));
    CHECK(vkGetEventStatus(dev, event) == VK_EVENT_RESET);
    std::puts("submit2 batches and arrays: ok");
    CHECK(!vkGetQueryPoolResults(dev, ts, 0, 2, sizeof(data), data, 24, flags | VK_QUERY_RESULT_WAIT_BIT));
    CHECK(data[1] && data[4] && data[2] == 77 && data[5] == 77);
    void* dst = nullptr;
    CHECK(!vkMapMemory(dev, bm, 0, 64, 0, &dst));
    auto* copied = static_cast<uint64_t*>(dst);
    CHECK(copied[1] == data[0] && copied[2] && copied[3] == data[3] && copied[4]);
    vkUnmapMemory(dev, bm);
    uint32_t occlusion[2] = {9, 0};
    CHECK(!vkGetQueryPoolResults(dev, occ, 0, 1, sizeof(occlusion), occlusion, 8, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT));
    CHECK(!occlusion[0] && occlusion[1]);
    if (stats) {
        uint64_t counters[3] = {1, 1, 0};
        CHECK(!vkGetQueryPoolResults(dev, stats, 0, 1, sizeof(counters), counters, 24, flags));
        CHECK(!counters[0] && !counters[1] && counters[2]);
        vkDestroyQueryPool(dev, stats, nullptr);
    }
    std::puts("timestamp copy and occlusion readback: ok");
    waits[0].value = 7;
    VkSubmitInfo2 pending{VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, 1, waits};
    CHECK(!vkQueueSubmit2KHR(queue, 1, &pending, {}));
    sig.value = 7;
    std::thread release([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        signaled = vkSignalSemaphore(dev, &sig);
    });
    auto idle = vkDeviceWaitIdle(dev);
    release.join();
    CHECK(!idle && !signaled);
    vkDestroyEvent(dev, event, nullptr);
    vkDestroyQueryPool(dev, ts, nullptr);
    vkDestroyQueryPool(dev, occ, nullptr);
    CHECK(vkGetQueryPoolResults(dev, ts, 0, 1, 8, data, 8, VK_QUERY_RESULT_64_BIT) < 0);
    for (auto s : pair) vkDestroySemaphore(dev, s, nullptr);
    CHECK(vkGetSemaphoreCounterValueKHR(dev, pair[0], &value) < 0);
    vkDestroySemaphore(dev, binary, nullptr);
    vkDestroyDevice(dev, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::puts("queue progress and stale handles: ok");
    return 0;
}
