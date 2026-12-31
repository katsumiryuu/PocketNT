#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <cstdio>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
static PFN_vkGetInstanceProcAddr lookup;
#define LOAD(f) auto f = reinterpret_cast<PFN_##f>(lookup(nullptr, #f))
#else
extern "C" void* test_lookup(const char*);
#define LOAD(f) auto f = reinterpret_cast<PFN_##f>(test_lookup(#f))
#endif
#define CHECK(x) do { if (!(x)) { std::printf("failed line %d: %s\n", __LINE__, #x); return 1; } } while (0)
/* glslc -O input.vert
#version 450
layout(location=0) in vec2 pos;
void main() { gl_Position=vec4(pos,0.5,1); }
*/
static constexpr uint32_t vert[] = {
    0x7230203, 0x10000, 0xd000a, 0x1b, 0x0, 0x20011, 0x1, 0x6000b, 0x1, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x0, 0x3000e, 0x0, 0x1, 0x7000f, 0x0, 0x4, 0x6e69616d,
    0x0, 0xd, 0x12, 0x50048, 0xb, 0x0, 0xb, 0x0, 0x50048, 0xb,
    0x1, 0xb, 0x1, 0x50048, 0xb, 0x2, 0xb, 0x3, 0x50048, 0xb,
    0x3, 0xb, 0x4, 0x30047, 0xb, 0x2, 0x40047, 0x12, 0x1e, 0x0,
    0x20013, 0x2, 0x30021, 0x3, 0x2, 0x30016, 0x6, 0x20, 0x40017, 0x7,
    0x6, 0x4, 0x40015, 0x8, 0x20, 0x0, 0x4002b, 0x8, 0x9, 0x1,
    0x4001c, 0xa, 0x6, 0x9, 0x6001e, 0xb, 0x7, 0x6, 0xa, 0xa,
    0x40020, 0xc, 0x3, 0xb, 0x4003b, 0xc, 0xd, 0x3, 0x40015, 0xe,
    0x20, 0x1, 0x4002b, 0xe, 0xf, 0x0, 0x40017, 0x10, 0x6, 0x2,
    0x40020, 0x11, 0x1, 0x10, 0x4003b, 0x11, 0x12, 0x1, 0x4002b, 0x6,
    0x14, 0x3f000000, 0x4002b, 0x6, 0x15, 0x3f800000, 0x40020, 0x19, 0x3, 0x7,
    0x50036, 0x2, 0x4, 0x0, 0x3, 0x200f8, 0x5, 0x4003d, 0x10, 0x13,
    0x12, 0x50051, 0x6, 0x16, 0x13, 0x0, 0x50051, 0x6, 0x17, 0x13,
    0x1, 0x70050, 0x7, 0x18, 0x16, 0x17, 0x14, 0x15, 0x50041, 0x19,
    0x1a, 0xd, 0xf, 0x3003e, 0x1a, 0x18, 0x100fd, 0x10038,
};
/* glslc -O input.frag
#version 450
layout(push_constant) uniform Tint { vec4 color; } tint;
layout(location=0) out vec4 target;
void main() { target=tint.color; }
*/
static constexpr uint32_t frag[] = {
    0x7230203, 0x10000, 0xd000a, 0x12, 0x0, 0x20011, 0x1, 0x6000b, 0x1, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x0, 0x3000e, 0x0, 0x1, 0x6000f, 0x4, 0x4, 0x6e69616d,
    0x0, 0x9, 0x30010, 0x4, 0x7, 0x40047, 0x9, 0x1e, 0x0, 0x50048,
    0xa, 0x0, 0x23, 0x0, 0x30047, 0xa, 0x2, 0x20013, 0x2, 0x30021,
    0x3, 0x2, 0x30016, 0x6, 0x20, 0x40017, 0x7, 0x6, 0x4, 0x40020,
    0x8, 0x3, 0x7, 0x4003b, 0x8, 0x9, 0x3, 0x3001e, 0xa, 0x7,
    0x40020, 0xb, 0x9, 0xa, 0x4003b, 0xb, 0xc, 0x9, 0x40015, 0xd,
    0x20, 0x1, 0x4002b, 0xd, 0xe, 0x0, 0x40020, 0xf, 0x9, 0x7,
    0x50036, 0x2, 0x4, 0x0, 0x3, 0x200f8, 0x5, 0x50041, 0xf, 0x10,
    0xc, 0xe, 0x4003d, 0x7, 0x11, 0x10, 0x3003e, 0x9, 0x11, 0x100fd,
    0x10038,
};
/* glslc -O mrt.frag
#version 450
layout(push_constant) uniform Tint { vec4 color; } tint;
layout(location=0) out vec4 target;
layout(location=1) out vec4 other;
void main() { target=tint.color; other=tint.color.bgra; }
*/
static constexpr uint32_t mrt[] = {
    0x7230203, 0x10000, 0xd000a, 0x16, 0x0, 0x20011, 0x1, 0x6000b, 0x1, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x0, 0x3000e, 0x0, 0x1, 0x7000f, 0x4, 0x4, 0x6e69616d,
    0x0, 0x9, 0x12, 0x30010, 0x4, 0x7, 0x40047, 0x9, 0x1e, 0x0,
    0x50048, 0xa, 0x0, 0x23, 0x0, 0x30047, 0xa, 0x2, 0x40047, 0x12,
    0x1e, 0x1, 0x20013, 0x2, 0x30021, 0x3, 0x2, 0x30016, 0x6, 0x20,
    0x40017, 0x7, 0x6, 0x4, 0x40020, 0x8, 0x3, 0x7, 0x4003b, 0x8,
    0x9, 0x3, 0x3001e, 0xa, 0x7, 0x40020, 0xb, 0x9, 0xa, 0x4003b,
    0xb, 0xc, 0x9, 0x40015, 0xd, 0x20, 0x1, 0x4002b, 0xd, 0xe,
    0x0, 0x40020, 0xf, 0x9, 0x7, 0x4003b, 0x8, 0x12, 0x3, 0x50036,
    0x2, 0x4, 0x0, 0x3, 0x200f8, 0x5, 0x50041, 0xf, 0x10, 0xc,
    0xe, 0x4003d, 0x7, 0x11, 0x10, 0x3003e, 0x9, 0x11, 0x9004f, 0x7,
    0x15, 0x11, 0x11, 0x2, 0x1, 0x0, 0x3, 0x3003e, 0x12, 0x15,
    0x100fd, 0x10038,
};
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
    LOAD(vkCreateDevice); LOAD(vkGetDeviceQueue); LOAD(vkGetPhysicalDeviceMemoryProperties);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties); LOAD(vkCreateCommandPool); LOAD(vkAllocateCommandBuffers);
    LOAD(vkCreateBuffer); LOAD(vkGetBufferMemoryRequirements); LOAD(vkBindBufferMemory);
    LOAD(vkCreateImage); LOAD(vkGetImageMemoryRequirements); LOAD(vkBindImageMemory); LOAD(vkCreateImageView);
    LOAD(vkAllocateMemory); LOAD(vkMapMemory); LOAD(vkUnmapMemory);
    LOAD(vkCreateRenderPass); LOAD(vkCreateFramebuffer); LOAD(vkCreatePipelineLayout);
    LOAD(vkCreateShaderModule); LOAD(vkCreateGraphicsPipelines); LOAD(vkBeginCommandBuffer); LOAD(vkEndCommandBuffer);
    LOAD(vkCmdBeginRenderPass); LOAD(vkCmdEndRenderPass); LOAD(vkCmdBindPipeline); LOAD(vkCmdBindVertexBuffers);
    LOAD(vkCmdSetViewport); LOAD(vkCmdSetScissor); LOAD(vkCmdPushConstants); LOAD(vkCmdDraw);
    LOAD(vkCmdPipelineBarrier); LOAD(vkCmdCopyImageToBuffer); LOAD(vkQueueSubmit); LOAD(vkQueueWaitIdle);
    LOAD(vkDestroyDevice); LOAD(vkDestroyInstance);
    CHECK(vkCmdPushConstants && vkCmdSetViewport && vkCmdSetScissor && vkCmdBindVertexBuffers);
    VkQueueFamilyProperties q[32]{};
    uint32_t nq = 32, family = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, q);
    while (family < nq && !(q[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    CHECK(family < nq);
    float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &qi};
    VkDevice dev{};
    CHECK(!vkCreateDevice(pd, &di, nullptr, &dev));
    LOAD(vkGetDeviceProcAddr); LOAD(vkGetPhysicalDeviceFeatures2KHR); LOAD(vkGetPhysicalDeviceImageFormatProperties);
    LOAD(vkCmdBeginRendering); LOAD(vkCmdEndRenderingKHR); LOAD(vkCmdBeginRenderingKHR); LOAD(vkCmdEndRendering);
    CHECK(!vkGetDeviceProcAddr(dev,"vkCmdBeginRenderingKHR") && !vkGetDeviceProcAddr(dev,"vkCmdEndRendering"));
    vkDestroyDevice(dev,nullptr);
    VkPhysicalDeviceDynamicRenderingFeatures dr{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&dr};
    vkGetPhysicalDeviceFeatures2KHR(pd,&features);
    CHECK(dr.dynamicRendering);
    di.pNext = &dr;
    const char* ext = VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME;
    di.enabledExtensionCount = 1;
    di.ppEnabledExtensionNames = &ext;
    CHECK(vkCreateDevice(pd,&di,nullptr,&dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    di.enabledExtensionCount = 0;
    CHECK(!vkCreateDevice(pd,&di,nullptr,&dev));
    CHECK(vkGetDeviceProcAddr(dev,"vkCmdBeginRendering") && vkGetDeviceProcAddr(dev,"vkCmdEndRenderingKHR"));
    CHECK(vkCmdBeginRendering && vkCmdEndRendering && vkCmdBeginRenderingKHR && vkCmdEndRenderingKHR);
    VkQueue queue{};
    vkGetDeviceQueue(dev, family, 0, &queue);
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(pd, &mem);
    auto allocate = [&](VkMemoryRequirements r, uint32_t flags, VkDeviceMemory& m) {
        for (uint32_t i = 0; i < mem.memoryTypeCount; ++i) {
            if ((r.memoryTypeBits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & flags) == flags) {
                VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, r.size, i};
                return vkAllocateMemory(dev, &ai, nullptr, &m) == VK_SUCCESS;
            }
        }
        return false;
    };
    constexpr uint32_t side = 16, bytes = side * side * 4;
    constexpr auto format = VK_FORMAT_R8G8B8A8_UNORM;
    VkMemoryRequirements needs{};
    VkBuffer buf{};
    VkDeviceMemory host{}, local{};
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, 2 * bytes + 32,
                          VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    CHECK(!vkCreateBuffer(dev, &bi, nullptr, &buf));
    vkGetBufferMemoryRequirements(dev, buf, &needs);
    CHECK(allocate(needs, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, host));
    CHECK(!vkBindBufferMemory(dev, buf, host, 0));
    void* ptr{};
    float xy[] = {-1,-1, 3,-1, -1,3};
    CHECK(!vkMapMemory(dev, host, 0, sizeof(xy), 0, &ptr));
    std::memcpy(ptr, xy, sizeof(xy));
    vkUnmapMemory(dev, host);
    VkImage image{};
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, 0, VK_IMAGE_TYPE_2D, format,
                         {side,side,1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    CHECK(!vkCreateImage(dev, &ii, nullptr, &image));
    vkGetImageMemoryRequirements(dev, image, &needs);
    CHECK(allocate(needs, 0, local));
    CHECK(!vkBindImageMemory(dev, image, local, 0));
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0, image, VK_IMAGE_VIEW_TYPE_2D, format, {}, range};
    VkImageView view{};
    CHECK(!vkCreateImageView(dev, &vi, nullptr, &view));
    VkAttachmentDescription att{0, format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
                                VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{0,VK_PIPELINE_BIND_POINT_GRAPHICS,0,nullptr,1,&ref};
    VkRenderPassCreateInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,nullptr,0,1,&att,1,&sub};
    VkRenderPass pass{};
    CHECK(!vkCreateRenderPass(dev,&ri,nullptr,&pass));
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,nullptr,0,pass,1,&view,side,side,1};
    VkFramebuffer frame{};
    CHECK(!vkCreateFramebuffer(dev,&fi,nullptr,&frame));
    VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT,0,132};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,0,nullptr,1,&push};
    VkPipelineLayout layout{};
    CHECK(vkCreatePipelineLayout(dev,&li,nullptr,&layout) < 0);
    push.size = 16;
    CHECK(!vkCreatePipelineLayout(dev,&li,nullptr,&layout));
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (int i=0; i<2; ++i) {
        VkShaderModuleCreateInfo shader{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,
                                         i ? sizeof(frag) : sizeof(vert), i ? frag : vert};
        stages[i] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,
                     i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT,{},"main"};
        CHECK(!vkCreateShaderModule(dev,&shader,nullptr,&stages[i].module));
    }
    VkVertexInputBindingDescription binding{1,8,VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attr{0,0,VK_FORMAT_R32G32_SFLOAT,0};
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,nullptr,0,1,&binding,1,&attr};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,nullptr,0,VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,nullptr,0,1,nullptr,1,nullptr};
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,nullptr,0,VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState blend{VK_TRUE,VK_BLEND_FACTOR_SRC_ALPHA,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                            VK_BLEND_OP_ADD,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,VK_BLEND_OP_ADD,15};
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,nullptr,0,VK_FALSE,{},1,&blend};
    VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,2,states};
    VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,nullptr,0,2,stages,&input,&assembly,nullptr,
                                    &viewport,&raster,&ms,nullptr,&cb,&dyn,layout,pass};
    VkPipeline pipeline{};
    CHECK(vkCreateGraphicsPipelines(dev,{},1,&pi,nullptr,&pipeline) < 0);
    attr.binding = 1;
    CHECK(!vkCreateGraphicsPipelines(dev,{},1,&pi,nullptr,&pipeline));
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,nullptr,0,family};
    VkCommandPool pool{};
    CHECK(!vkCreateCommandPool(dev,&poolInfo,nullptr,&pool));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,7};
    VkCommandBuffer cmds[7]{};
    CHECK(!vkAllocateCommandBuffers(dev,&ai,cmds));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    float tint[]{1,0,0,0.5f};
    CHECK(!vkBeginCommandBuffer(cmds[1],&begin));
    vkCmdPushConstants(cmds[1],layout,VK_SHADER_STAGE_VERTEX_BIT,0,16,tint);
    CHECK(vkEndCommandBuffer(cmds[1]) < 0);
    std::puts("layout, stage and vertex guards: ok");
    auto cmd = cmds[0];
    CHECK(!vkBeginCommandBuffer(cmd,&begin));
    VkClearValue blue{};
    blue.color.float32[2] = blue.color.float32[3] = 1;
    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,nullptr,pass,frame,{{0,0},{side,side}},1,&blue};
    LOAD(vkCmdClearAttachments); CHECK(vkCmdClearAttachments);
    VkClearValue black{};
    rp.pClearValues=&black;
    vkCmdBeginRenderPass(cmd,&rp,VK_SUBPASS_CONTENTS_INLINE);
    VkClearAttachment clear{VK_IMAGE_ASPECT_COLOR_BIT,0,blue};
    VkClearRect whole{rp.renderArea,0,1};
    vkCmdClearAttachments(cmd,1,&clear,1,&whole);
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd,1,1,&buf,&offset);
    VkViewport vp{0,0,side,side,0,1};
    VkRect2D left{{0,0},{side/2,side}};
    vkCmdSetViewport(cmd,0,1,&vp);
    vkCmdSetScissor(cmd,0,1,&left);
    vkCmdPushConstants(cmd,layout,push.stageFlags,0,16,tint);
    vkCmdDraw(cmd,3,1,0,0);
    vkCmdEndRenderPass(cmd);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,image,range};
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    VkBufferImageCopy copy{32,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{},{side,side,1}};
    vkCmdCopyImageToBuffer(cmd,image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,buf,1,&copy);
    CHECK(!vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&cmd};
    CHECK(!vkQueueSubmit(queue,1,&submit,{}));
    CHECK(!vkQueueWaitIdle(queue));
    CHECK(!vkMapMemory(dev,host,0,bytes+32,0,&ptr));
    for (unsigned i=0; i<side*side; ++i) {
        auto pixel = static_cast<unsigned char*>(ptr)+32+4*i;
        CHECK(pixel[1] == 0 && pixel[3] == 255);
        if (i%side < side/2) {
            CHECK(pixel[0] >= 127 && pixel[0] <= 128 && pixel[2] >= 127 && pixel[2] <= 128);
        } else {
            CHECK(pixel[0] == 0 && pixel[2] == 255);
        }
    }
    vkUnmapMemory(dev,host);
    std::puts("legacy vertex, push, dynamic scissor and blend pixels: ok");
    LOAD(vkCmdSetStencilReference); LOAD(vkCmdSetStencilCompareMask); LOAD(vkCmdSetStencilWriteMask);
    CHECK(vkCmdSetStencilReference && vkCmdSetStencilCompareMask && vkCmdSetStencilWriteMask);
    VkDynamicState expanded[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_STENCIL_REFERENCE,
                              VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK};
    dyn.dynamicStateCount = 5;
    dyn.pDynamicStates = expanded;
    VkImageFormatProperties support{};
    VkFormat depthFormat = VK_FORMAT_D24_UNORM_S8_UINT;
    auto depthSupported = [&] {
        return !vkGetPhysicalDeviceImageFormatProperties(pd,depthFormat,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,0,&support) && (support.sampleCounts & VK_SAMPLE_COUNT_4_BIT);
    };
    if (!depthSupported()) depthFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
    CHECK(depthSupported());
    VkImage images[5]{};
    VkImageView views[5]{};
    VkDeviceMemory storage[5]{};
    VkImageSubresourceRange dsRange{VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT,0,1,0,1};
    for (int i=0; i<5; ++i) {
        ii.samples = i<2 ? VK_SAMPLE_COUNT_1_BIT : VK_SAMPLE_COUNT_4_BIT;
        if (i>=2) ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (i==4) {
            ii.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
            ii.format = vi.format = depthFormat;
            vi.subresourceRange = dsRange;
        }
        CHECK(!vkCreateImage(dev,&ii,nullptr,&images[i]));
        vkGetImageMemoryRequirements(dev,images[i],&needs);
        CHECK(allocate(needs,0,storage[i]));
        CHECK(!vkBindImageMemory(dev,images[i],storage[i],0));
        vi.image = images[i];
        CHECK(!vkCreateImageView(dev,&vi,nullptr,&views[i]));
    }
    VkShaderModuleCreateInfo fs{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,sizeof(mrt),mrt};
    CHECK(!vkCreateShaderModule(dev,&fs,nullptr,&stages[1].module));
    VkFormat formats[]{format,format};
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,nullptr,1,2,formats,depthFormat,depthFormat};
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = ds.depthWriteEnable = ds.stencilTestEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_LESS;
    ds.front = ds.back = {VK_STENCIL_OP_KEEP,VK_STENCIL_OP_KEEP,VK_STENCIL_OP_KEEP,VK_COMPARE_OP_EQUAL,255,255,7};
    pi.pDepthStencilState = &ds;
    pi.pNext = &rendering;
    pi.renderPass = {};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_4_BIT;
    VkPipelineColorBlendAttachmentState targets[]{blend,blend};
    cb.attachmentCount = 2;
    cb.pAttachments = targets;
    CHECK(vkCreateGraphicsPipelines(dev,{},1,&pi,nullptr,&pipeline) < 0);
    rendering.viewMask = 0;
    CHECK(!vkCreateGraphicsPipelines(dev,{},1,&pi,nullptr,&pipeline));
    VkRenderingAttachmentInfo colors[2]{};
    for (int i=0; i<2; ++i) {
        colors[i] = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,nullptr,views[i+2],VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_RESOLVE_MODE_AVERAGE_BIT,views[i],VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE};
        colors[i].clearValue.color.float32[1] = colors[i].clearValue.color.float32[3] = 1;
    }
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,nullptr,views[4],
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,VK_RESOLVE_MODE_NONE,{}, {},VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE};
    depth.clearValue.depthStencil = {1,7};
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO,nullptr,0,rp.renderArea,1,0,2,colors,&depth,&depth};
    for (int i=3; i<6; ++i) {
        CHECK(!vkBeginCommandBuffer(cmds[i],&begin));
        auto bad = info;
        if (i==3) bad.colorAttachmentCount = 9;
        if (i==4) bad.renderArea.extent.width++;
        if (i==5) vkCmdEndRendering(cmds[i]);
        else vkCmdBeginRendering(cmds[i],&bad);
        CHECK(vkEndCommandBuffer(cmds[i]) < 0);
    }
    CHECK(!vkBeginCommandBuffer(cmds[6],&begin));
    VkRenderingInfo empty{VK_STRUCTURE_TYPE_RENDERING_INFO,nullptr,0,rp.renderArea,1};
    vkCmdBeginRendering(cmds[6],&empty);
    vkCmdBeginRenderingKHR(cmds[6],&empty);
    vkCmdEndRendering(cmds[6]);
    CHECK(vkEndCommandBuffer(cmds[6]) < 0);
    std::puts("rendering feature, aliases and negative guards: ok");
    cmd = cmds[2];
    CHECK(!vkBeginCommandBuffer(cmd,&begin));
    auto transition = [&](int i, VkImageLayout oldLayout, VkImageLayout layout, VkAccessFlags from, VkAccessFlags to) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,nullptr,from,to,oldLayout,layout,
            VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,images[i],i==4 ? dsRange : range};
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,
                             0,nullptr,0,nullptr,1,&b);
    };
    for (int i=0; i<5; ++i)
        transition(i,VK_IMAGE_LAYOUT_UNDEFINED,i==4 ? depth.imageLayout : colors[0].imageLayout,0,
                   VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT);
    vkCmdBeginRenderingKHR(cmd,&info);
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
    vkCmdBindVertexBuffers(cmd,1,1,&buf,&offset);
    vkCmdSetViewport(cmd,0,1,&vp);
    vkCmdSetScissor(cmd,0,1,&left);
    vkCmdSetStencilCompareMask(cmd,VK_STENCIL_FACE_FRONT_AND_BACK,255);
    vkCmdSetStencilWriteMask(cmd,VK_STENCIL_FACE_FRONT_AND_BACK,255);
    vkCmdSetStencilReference(cmd,VK_STENCIL_FACE_FRONT_AND_BACK,6);
    vkCmdSetScissor(cmd,0,1,&rp.renderArea);
    tint[3] = 1;
    vkCmdPushConstants(cmd,layout,push.stageFlags,0,16,tint);
    vkCmdDraw(cmd,3,1,0,0); // Wrong reference must leave both targets green.
    vkCmdSetStencilReference(cmd,VK_STENCIL_FACE_FRONT_AND_BACK,7);
    vkCmdSetScissor(cmd,0,1,&left);
    vkCmdPushConstants(cmd,layout,push.stageFlags,0,16,tint);
    vkCmdDraw(cmd,3,1,0,0);
    tint[0] = 0; // Equal depth must fail the second draw.
    vkCmdPushConstants(cmd,layout,push.stageFlags,0,16,tint);
    vkCmdDraw(cmd,3,1,0,0);
    vkCmdEndRendering(cmd);
    for (int i=0; i<5; ++i) {
        auto layout = i==4 ? depth.imageLayout : colors[0].imageLayout;
        transition(i,layout,layout,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_MEMORY_READ_BIT);
    }
    for (auto& c : colors) c.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    vkCmdBeginRendering(cmd,&info);
    vkCmdEndRenderingKHR(cmd);
    for (int i=0; i<2; ++i) {
        transition(i,colors[i].imageLayout,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
        copy.bufferOffset = 32+i*bytes;
        vkCmdCopyImageToBuffer(cmd,images[i],VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,buf,1,&copy);
    }
    CHECK(!vkEndCommandBuffer(cmd));
    CHECK(!vkQueueSubmit(queue,1,&submit,{}));
    CHECK(!vkQueueWaitIdle(queue));
    CHECK(!vkMapMemory(dev,host,0,2*bytes+32,0,&ptr));
    for (unsigned i=0; i<2*side*side; ++i) {
        auto pixel = static_cast<unsigned char*>(ptr)+32+4*i;
        unsigned channel = i%side >= side/2 ? 1 : (i<side*side ? 0 : 2);
        CHECK(pixel[channel] == 255 && pixel[(channel+1)%3] == 0 && pixel[(channel+2)%3] == 0 && pixel[3] == 255);
    }
    vkUnmapMemory(dev,host);
    std::puts("dynamic MRT, load/store, depth-stencil and 4x resolve pixels: ok");
    vkDestroyDevice(dev,nullptr);
    vkDestroyInstance(instance,nullptr);
    return 0;
}
