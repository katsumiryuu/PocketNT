#include <cstddef>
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
/* glslc -O resource.comp
#version 450
layout(local_size_x=1) in;
layout(constant_id=7) const uint multiplier=3;
layout(binding=0) buffer Output { uint values[]; } dst;
layout(binding=1) uniform usamplerBuffer src;
layout(push_constant) uniform Params { uint base; } pc;
void main() {
    uint i=gl_GlobalInvocationID.x;
    dst.values[pc.base+i]=texelFetch(src,int(i)).x*multiplier+pc.base;
}
*/
static constexpr uint32_t shader[] = {
    0x7230203, 0x10000, 0xd000a, 0x32, 0x0, 0x20011, 0x1, 0x20011, 0x2e, 0x6000b,
    0x1, 0x4c534c47, 0x6474732e, 0x3035342e, 0x0, 0x3000e, 0x0, 0x1, 0x6000f, 0x5,
    0x4, 0x6e69616d, 0x0, 0xb, 0x60010, 0x4, 0x11, 0x1, 0x1, 0x1,
    0x40047, 0xb, 0xb, 0x1c, 0x40047, 0x10, 0x6, 0x4, 0x50048, 0x11,
    0x0, 0x23, 0x0, 0x30047, 0x11, 0x3, 0x40047, 0x13, 0x22, 0x0,
    0x40047, 0x13, 0x21, 0x0, 0x50048, 0x16, 0x0, 0x23, 0x0, 0x30047,
    0x16, 0x2, 0x40047, 0x21, 0x22, 0x0, 0x40047, 0x21, 0x21, 0x1,
    0x40047, 0x29, 0x1, 0x7, 0x40047, 0x31, 0xb, 0x19, 0x20013, 0x2,
    0x30021, 0x3, 0x2, 0x40015, 0x6, 0x20, 0x0, 0x40017, 0x9, 0x6,
    0x3, 0x40020, 0xa, 0x1, 0x9, 0x4003b, 0xa, 0xb, 0x1, 0x4002b,
    0x6, 0xc, 0x0, 0x40020, 0xd, 0x1, 0x6, 0x3001d, 0x10, 0x6,
    0x3001e, 0x11, 0x10, 0x40020, 0x12, 0x2, 0x11, 0x4003b, 0x12, 0x13,
    0x2, 0x40015, 0x14, 0x20, 0x1, 0x4002b, 0x14, 0x15, 0x0, 0x3001e,
    0x16, 0x6, 0x40020, 0x17, 0x9, 0x16, 0x4003b, 0x17, 0x18, 0x9,
    0x40020, 0x19, 0x9, 0x6, 0x90019, 0x1e, 0x6, 0x5, 0x0, 0x0,
    0x0, 0x1, 0x0, 0x3001b, 0x1f, 0x1e, 0x40020, 0x20, 0x0, 0x1f,
    0x4003b, 0x20, 0x21, 0x0, 0x40017, 0x26, 0x6, 0x4, 0x40032, 0x6,
    0x29, 0x3, 0x40020, 0x2e, 0x2, 0x6, 0x4002b, 0x6, 0x30, 0x1,
    0x6002c, 0x9, 0x31, 0x30, 0x30, 0x30, 0x50036, 0x2, 0x4, 0x0,
    0x3, 0x200f8, 0x5, 0x50041, 0xd, 0xe, 0xb, 0xc, 0x4003d, 0x6,
    0xf, 0xe, 0x50041, 0x19, 0x1a, 0x18, 0x15, 0x4003d, 0x6, 0x1b,
    0x1a, 0x50080, 0x6, 0x1d, 0x1b, 0xf, 0x4003d, 0x1f, 0x22, 0x21,
    0x4007c, 0x14, 0x24, 0xf, 0x40064, 0x1e, 0x25, 0x22, 0x5005f, 0x26,
    0x27, 0x25, 0x24, 0x50051, 0x6, 0x28, 0x27, 0x0, 0x50084, 0x6,
    0x2a, 0x28, 0x29, 0x50080, 0x6, 0x2d, 0x2a, 0x1b, 0x60041, 0x2e,
    0x2f, 0x13, 0x15, 0x1d, 0x3003e, 0x2f, 0x2d, 0x100fd, 0x10038,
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
    #define REQUIRE(name) LOAD(name); CHECK(name)
    REQUIRE(vkCreateDevice);
    REQUIRE(vkDestroyDevice);
    REQUIRE(vkDestroyInstance);
    REQUIRE(vkGetDeviceQueue);
    REQUIRE(vkGetPhysicalDeviceProperties);
    REQUIRE(vkGetPhysicalDeviceMemoryProperties);
    REQUIRE(vkGetPhysicalDeviceQueueFamilyProperties);
    REQUIRE(vkCreateBuffer);
    REQUIRE(vkCreateBufferView);
    REQUIRE(vkDestroyBufferView);
    REQUIRE(vkGetBufferMemoryRequirements);
    REQUIRE(vkBindBufferMemory);
    REQUIRE(vkAllocateMemory);
    REQUIRE(vkMapMemory);
    REQUIRE(vkUnmapMemory);
    REQUIRE(vkCreateDescriptorPool);
    REQUIRE(vkCreateDescriptorSetLayout);
    REQUIRE(vkAllocateDescriptorSets);
    REQUIRE(vkFreeDescriptorSets);
    REQUIRE(vkResetDescriptorPool);
    REQUIRE(vkDestroyDescriptorPool);
    REQUIRE(vkDestroyDescriptorSetLayout);
    REQUIRE(vkCreateDescriptorUpdateTemplateKHR);
    REQUIRE(vkUpdateDescriptorSetWithTemplate);
    REQUIRE(vkDestroyDescriptorUpdateTemplate);
    REQUIRE(vkUpdateDescriptorSets);
    REQUIRE(vkCreateSampler);
    REQUIRE(vkDestroySampler);
    REQUIRE(vkCreatePipelineLayout);
    REQUIRE(vkCreateShaderModule);
    REQUIRE(vkCreateComputePipelines);
    REQUIRE(vkCreateCommandPool);
    REQUIRE(vkAllocateCommandBuffers);
    REQUIRE(vkBeginCommandBuffer);
    REQUIRE(vkEndCommandBuffer);
    REQUIRE(vkCmdBindPipeline);
    REQUIRE(vkCmdBindDescriptorSets);
    REQUIRE(vkCmdPushConstants);
    REQUIRE(vkCmdDispatch);
    REQUIRE(vkCmdDispatchIndirect);
    REQUIRE(vkCmdFillBuffer);
    REQUIRE(vkCmdUpdateBuffer);
    REQUIRE(vkCmdCopyBuffer2KHR);
    REQUIRE(vkCmdPipelineBarrier2);
    REQUIRE(vkQueueSubmit);
    REQUIRE(vkQueueWaitIdle);
    REQUIRE(vkCreateImage);
    REQUIRE(vkGetImageMemoryRequirements);
    REQUIRE(vkBindImageMemory);
    REQUIRE(vkCmdClearColorImage);
    REQUIRE(vkCmdClearDepthStencilImage);
    REQUIRE(vkCmdBlitImage2KHR);
    REQUIRE(vkCmdCopyImage2);
    REQUIRE(vkCmdCopyBufferToImage2);
    REQUIRE(vkCmdCopyImageToBuffer2KHR);
    REQUIRE(vkCmdResolveImage2);
    VkQueueFamilyProperties q[32]{};
    uint32_t nq = 32, family = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, q);
    while (family < nq && (q[family].queueFlags & 3u)!=3u) ++family;
    CHECK(family < nq);
    float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &qi};
    VkDevice dev{};
    VkPhysicalDeviceSynchronization2Features sync{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES,nullptr,VK_TRUE};
    di.pNext=&sync;
    CHECK(!vkCreateDevice(pd,&di,nullptr,&dev));
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(pd,&props);
    CHECK(props.limits.maxComputeWorkGroupCount[0]>=16 && props.limits.maxComputeWorkGroupInvocations);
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
    VkBuffer buf{};
    VkDeviceMemory memory{};
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,nullptr,0,4096,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|
        VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT};
    CHECK(!vkCreateBuffer(dev,&bi,nullptr,&buf));
    VkMemoryRequirements needs{};
    vkGetBufferMemoryRequirements(dev,buf,&needs);
    CHECK(allocate(needs,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,memory));
    CHECK(!vkBindBufferMemory(dev,buf,memory,0));
    VkBufferViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,nullptr,0,buf,VK_FORMAT_R32_UINT,0,64};
    VkBufferView view{};
    viewInfo.offset=4096;
    CHECK(vkCreateBufferView(dev,&viewInfo,nullptr,&view)<0);
    viewInfo.offset=0;
    CHECK(!vkCreateBufferView(dev,&viewInfo,nullptr,&view));
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkSampler sampler{};
    CHECK(!vkCreateSampler(dev,&sci,nullptr,&sampler));
    VkDescriptorSetLayoutBinding bindings[]={
        {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {1,VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {2,VK_DESCRIPTOR_TYPE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,&sampler}};
    VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,3,bindings};
    VkDescriptorSetLayout layout{};
    CHECK(!vkCreateDescriptorSetLayout(dev,&layoutInfo,nullptr,&layout));
    VkDescriptorPoolSize sizes[]={{bindings[0].descriptorType,2},{bindings[1].descriptorType,2},{bindings[2].descriptorType,2}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,
        VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,2,3,sizes};
    VkDescriptorPool pool{};
    CHECK(!vkCreateDescriptorPool(dev,&poolInfo,nullptr,&pool));
    VkDescriptorSetLayout layouts[]{layout,layout};
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,2,layouts};
    VkDescriptorSet sets[2]{},extra[2]{};
    CHECK(!vkAllocateDescriptorSets(dev,&alloc,sets));
    CHECK(vkAllocateDescriptorSets(dev,&alloc,extra)==VK_ERROR_OUT_OF_POOL_MEMORY && !extra[0] && !extra[1]);
    struct Payload { uint64_t padding; VkDescriptorBufferInfo buffer; VkBufferView texels; };
    Payload payload{0,{buf,0,128},view};
    VkDescriptorUpdateTemplateEntry entries[]={
        {0,0,1,bindings[0].descriptorType,offsetof(Payload,buffer),0},
        {1,0,1,bindings[1].descriptorType,offsetof(Payload,texels),0}};
    VkDescriptorUpdateTemplateCreateInfo ti{VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO,nullptr,
        0,2,entries,VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET,layout};
    VkDescriptorUpdateTemplate tmpl{};
    entries[1].dstBinding=77;
    CHECK(vkCreateDescriptorUpdateTemplateKHR(dev,&ti,nullptr,&tmpl)<0);
    entries[1].dstBinding=1;
    CHECK(!vkCreateDescriptorUpdateTemplateKHR(dev,&ti,nullptr,&tmpl));
    vkUpdateDescriptorSetWithTemplate(dev,sets[0],tmpl,&payload);
    vkDestroyDescriptorUpdateTemplate(dev,tmpl,nullptr);
    VkCopyDescriptorSet copies[]={{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,nullptr,sets[0],0,0,sets[1],0,0,1},
        {VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,nullptr,sets[0],1,0,sets[1],1,0,1}};
    vkUpdateDescriptorSets(dev,0,nullptr,2,copies);
    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT,0,4};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&layout,1,&push};
    VkPipelineLayout pl{};
    CHECK(!vkCreatePipelineLayout(dev,&pli,nullptr,&pl));
    VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,sizeof(shader),shader};
    VkShaderModule module{};
    CHECK(!vkCreateShaderModule(dev,&sm,nullptr,&module));
    uint32_t values[]{0,11};
    VkSpecializationMapEntry entry{7,4,5};
    VkSpecializationInfo spec{1,&entry,sizeof(values),values};
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,nullptr,0,
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_COMPUTE_BIT,module,"main",&spec},pl};
    VkPipeline pipe{};
    CHECK(vkCreateComputePipelines(dev,{},1,&ci,nullptr,&pipe)<0 && !pipe);
    entry.size=4;
    CHECK(!vkCreateComputePipelines(dev,{},1,&ci,nullptr,&pipe));
    std::puts("compute limits, specialization guard and pool exhaustion: ok");
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,nullptr,0,family};
    VkCommandPool commands{};
    CHECK(!vkCreateCommandPool(dev,&cp,nullptr,&commands));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,commands,VK_COMMAND_BUFFER_LEVEL_PRIMARY,4};
    VkCommandBuffer cmds[4]{};
    CHECK(!vkAllocateCommandBuffers(dev,&ai,cmds));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkCommandBuffer cmd=cmds[0];
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&cmd};
    auto finish=[&] {
        return !vkEndCommandBuffer(cmd) && !vkQueueSubmit(queue,1,&submit,{}) && !vkQueueWaitIdle(queue);
    };
    auto barrier=[&] {
        constexpr auto stages=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkMemoryBarrier2 m{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,nullptr,stages,VK_ACCESS_2_MEMORY_WRITE_BIT,
                           stages,VK_ACCESS_2_MEMORY_READ_BIT|VK_ACCESS_2_MEMORY_WRITE_BIT};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO,nullptr,0,1,&m};
        vkCmdPipelineBarrier2(cmd,&dep);
    };
    CHECK(!vkBeginCommandBuffer(cmd,&begin));
    uint32_t input[16], groups[]{16,1,1};
    for (unsigned i=0;i<16;++i) input[i]=13+i;
    vkCmdUpdateBuffer(cmd,buf,0,sizeof(input),input);
    vkCmdUpdateBuffer(cmd,buf,128,sizeof(groups),groups);
    vkCmdFillBuffer(cmd,buf,256,128,0xdeadbeef);
    barrier();
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipe);
    uint32_t dynamic=256,base=0;
    vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pl,0,1,&sets[1],1,&dynamic);
    vkCmdPushConstants(cmd,pl,push.stageFlags,0,4,&base);
    vkCmdDispatch(cmd,16,1,1);
    barrier();
    base=16;
    vkCmdPushConstants(cmd,pl,push.stageFlags,0,4,&base);
    vkCmdDispatchIndirect(cmd,buf,128);
    barrier();
    VkBufferCopy2 region{VK_STRUCTURE_TYPE_BUFFER_COPY_2,nullptr,256,512,128};
    VkCopyBufferInfo2 copy{VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2,nullptr,buf,buf,1,&region};
    vkCmdCopyBuffer2KHR(cmd,&copy);
    CHECK(finish());
    void* ptr{};
    CHECK(!vkMapMemory(dev,memory,0,4096,0,&ptr));
    for (unsigned i=0;i<32;++i) CHECK(static_cast<uint32_t*>(ptr)[128+i]==input[i%16]*11+(i>=16 ? 16 : 0));
    vkUnmapMemory(dev,memory);
    std::puts("template, descriptor copy, dynamic offset, texels and both dispatches: ok");
    CHECK(!vkFreeDescriptorSets(dev,pool,1,sets));
    CHECK(!vkResetDescriptorPool(dev,pool,0));
    CHECK(vkFreeDescriptorSets(dev,pool,1,&sets[1])<0);
    CHECK(!vkAllocateDescriptorSets(dev,&alloc,extra));
    CHECK(!vkFreeDescriptorSets(dev,pool,2,extra));
    std::puts("free, reset, stale handle and pool reuse: ok");

    cmd=cmds[1];
    CHECK(!vkBeginCommandBuffer(cmd,&begin));
    VkImage images[5]{};
    VkDeviceMemory allocations[5]{};
    for (int i=0;i<5;++i) {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,nullptr,0,VK_IMAGE_TYPE_2D,
            i==4 ? VK_FORMAT_D16_UNORM : VK_FORMAT_R8G8B8A8_UNORM,{8,8,1},1,1,
            i==3 ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        CHECK(!vkCreateImage(dev,&info,nullptr,&images[i]));
        vkGetImageMemoryRequirements(dev,images[i],&needs);
        CHECK(allocate(needs,0,allocations[i]));
        CHECK(!vkBindImageMemory(dev,images[i],allocations[i],0));
    }
    constexpr auto dst=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,src=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    auto transition=[&](int i,VkImageLayout old,VkImageLayout next) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,nullptr,
            VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,VK_ACCESS_2_MEMORY_WRITE_BIT,
            VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,VK_ACCESS_2_MEMORY_READ_BIT|VK_ACCESS_2_MEMORY_WRITE_BIT,
            old,next,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,images[i],
            {i==4 ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO,nullptr,0,0,nullptr,0,nullptr,1,&b};
        vkCmdPipelineBarrier2(cmd,&dep);
    };
    for (int i=0;i<5;++i) transition(i,VK_IMAGE_LAYOUT_UNDEFINED,dst);
    VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    VkClearColorValue red{{1,0,0,1}};
    vkCmdClearColorImage(cmd,images[3],dst,&red,1,&range);
    transition(3,dst,src);
    VkImageResolve2 resolve{VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2,nullptr,layer,{},layer,{},{8,8,1}};
    VkResolveImageInfo2 ri{VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2,nullptr,images[3],src,images[2],dst,1,&resolve};
    vkCmdResolveImage2(cmd,&ri);
    transition(2,dst,src);
    VkBufferImageCopy2 bc{VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2,nullptr,1024,0,0,layer,{},{8,8,1}};
    VkCopyImageToBufferInfo2 read{VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2,nullptr,images[2],src,buf,1,&bc};
    vkCmdCopyImageToBuffer2KHR(cmd,&read);
    vkCmdFillBuffer(cmd,buf,768,256,0xff00ff00);
    barrier();
    bc.bufferOffset=768;
    VkCopyBufferToImageInfo2 upload{VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2,nullptr,buf,images[0],dst,1,&bc};
    vkCmdCopyBufferToImage2(cmd,&upload);
    transition(0,dst,src);
    VkImageCopy2 ic{VK_STRUCTURE_TYPE_IMAGE_COPY_2,nullptr,layer,{},layer,{},{8,8,1}};
    VkCopyImageInfo2 ii{VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2,nullptr,images[0],src,images[1],dst,1,&ic};
    vkCmdCopyImage2(cmd,&ii);
    transition(1,dst,src);
    transition(2,src,dst);
    VkImageBlit2 blit{VK_STRUCTURE_TYPE_IMAGE_BLIT_2,nullptr,layer,{{},{8,8,1}},layer,{{},{4,8,1}}};
    VkBlitImageInfo2 bl{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2,nullptr,images[1],src,images[2],dst,1,&blit,VK_FILTER_NEAREST};
    vkCmdBlitImage2KHR(cmd,&bl);
    transition(2,dst,src);
    bc.bufferOffset=1280;
    vkCmdCopyImageToBuffer2KHR(cmd,&read);
    VkClearDepthStencilValue depth{1,0};
    range.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
    vkCmdClearDepthStencilImage(cmd,images[4],dst,&depth,1,&range);
    transition(4,dst,src);
    bc.bufferOffset=1536;
    bc.imageSubresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
    read.srcImage=images[4];
    vkCmdCopyImageToBuffer2KHR(cmd,&read);
    CHECK(finish());
    CHECK(!vkMapMemory(dev,memory,0,4096,0,&ptr));
    auto words=static_cast<uint32_t*>(ptr);
    for (unsigned i=0;i<64;++i) {
        CHECK(words[256+i]==0xff0000ff);
        CHECK(words[320+i]==(i%8<4 ? 0xff00ff00 : 0xff0000ff));
        CHECK(static_cast<uint16_t*>(ptr)[768+i]==65535);
    }
    vkUnmapMemory(dev,memory);
    std::puts("copy2, blit2, resolve2, color and depth readback: ok");
    CHECK(!vkBeginCommandBuffer(cmds[2],&begin));
    region.pNext=&ci;
    vkCmdCopyBuffer2KHR(cmds[2],&copy);
    CHECK(vkEndCommandBuffer(cmds[2])<0);
    CHECK(!vkBeginCommandBuffer(cmds[3],&begin));
    vkCmdBindPipeline(cmds[3],VK_PIPELINE_BIND_POINT_COMPUTE,pipe);
    vkCmdDispatchIndirect(cmds[3],buf,4092);
    CHECK(vkEndCommandBuffer(cmds[3])<0);
    std::puts("nested pNext and indirect bounds guards: ok");
    vkDestroyDescriptorPool(dev,pool,nullptr);
    vkDestroyDescriptorSetLayout(dev,layout,nullptr);
    vkDestroySampler(dev,sampler,nullptr);
    vkDestroyBufferView(dev,view,nullptr);
    vkDestroyDevice(dev,nullptr);
    vkDestroyInstance(instance,nullptr);
    return 0;
}
