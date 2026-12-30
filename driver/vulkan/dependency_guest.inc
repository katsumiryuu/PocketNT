// Vk*MemoryBarrier2 has pointer-width headers and 64-bit masks even on Win32.
struct Memory2Abi { u32 type; const void* next; wire::Memory masks; };
struct Buffer2Abi {
    u32 type; const void* next; wire::Memory masks;
    u32 srcFamily, dstFamily; u64 buffer, offset, size;
};
struct Image2Abi {
    u32 type; const void* next; wire::Memory masks;
    u32 oldLayout, newLayout, srcFamily, dstFamily; u64 image;
    u32 aspects, mip, levels, layer, layers;
};
struct DependencyAbi {
    u32 type; const void* next; u32 flags, memoryCount; const Memory2Abi* memory;
    u32 bufferCount; const Buffer2Abi* buffers; u32 imageCount; const Image2Abi* images;
};
static_assert(sizeof(Memory2Abi) == (sizeof(void*) == 8 ? 48 : 40));
static_assert(sizeof(Buffer2Abi) == (sizeof(void*) == 8 ? 80 : 72));
static_assert(sizeof(Image2Abi) == (sizeof(void*) == 8 ? 96 : 88));
static_assert(sizeof(DependencyAbi) == (sizeof(void*) == 8 ? 64 : 36));

bool encode_dependency(wire::Writer& w, const DependencyAbi& d, u64 event) {
    if (d.type != 1000314003 || d.next || (d.memoryCount && !d.memory) ||
        (d.bufferCount && !d.buffers) || (d.imageCount && !d.images)) return false;
    if (!w.put(wire::Barriers{event, d.flags, d.memoryCount, d.bufferCount, d.imageCount}) ||
        u64(d.memoryCount) * sizeof(wire::Memory) + u64(d.bufferCount) * sizeof(wire::Buffer) +
        u64(d.imageCount) * sizeof(wire::Image) > pntvk::kMaxQueryBytes - w.bytes.size()) return false;
    for (u32 i = 0; i < d.memoryCount; ++i) {
        const auto& m = d.memory[i];
        if (m.type != 1000314000 || m.next || !w.put(m.masks)) return false;
    }
    for (u32 i = 0; i < d.bufferCount; ++i) {
        const auto& b = d.buffers[i];
        if (b.type != 1000314001 || b.next ||
            !w.put(wire::Buffer{b.masks, b.srcFamily, b.dstFamily, b.buffer, b.offset, b.size})) return false;
    }
    for (u32 i = 0; i < d.imageCount; ++i) {
        const auto& b = d.images[i];
        if (b.type != 1000314002 || b.next ||
            !w.put(wire::Image{b.masks, b.oldLayout, b.newLayout, b.srcFamily, b.dstFamily, b.image,
                               b.aspects, b.mip, b.levels, b.layer, b.layers, 0})) return false;
    }
    return true;
}
void dependency(void* cmd, u32 op, u32 count, const u64* events, const DependencyAbi* infos) {
    auto* c = static_cast<DispatchableObject*>(cmd);
    if (!c) return;
    wire::Writer w;
    bool ok = (c->enabled & pntvk::kSync2) && infos && count && (events || op == wire::Barrier) &&
              count <= pntvk::kMaxQueryBytes / sizeof(wire::Barriers) &&
              w.put(wire::Dependency{c->owner_device, c->remote_handle, op, count});
    for (u32 i = 0; ok && i < count; ++i) ok = encode_dependency(w, infos[i], events ? events[i] : 0);
    if (!ok || rpc(pntvk::Op::Dependency, w) != VK_SUCCESS) c->recording_error = true;
}
void VKAPI_CALL pnt_vkCmdPipelineBarrier2(void* cmd, const DependencyAbi* dep) {
    dependency(cmd, wire::Barrier, 1, nullptr, dep);
}
void VKAPI_CALL pnt_vkCmdSetEvent2(void* cmd, u64 event, const DependencyAbi* dep) {
    dependency(cmd, wire::SetCmd, 1, &event, dep);
}
void VKAPI_CALL pnt_vkCmdWaitEvents2(void* cmd, u32 count, const u64* events, const DependencyAbi* deps) {
    dependency(cmd, wire::WaitCmd, count, events, deps);
}
void VKAPI_CALL pnt_vkCmdResetEvent2(void* cmd, u64 event, u64 stage) {
    auto* c = static_cast<DispatchableObject*>(cmd);
    if (!c) return;
    if (single_rpc(pntvk::Op::Event, wire::Event{c->owner_device, event, c->remote_handle, stage, wire::ResetCmd, 0}))
        c->recording_error = true;
}
VkResult VKAPI_CALL pnt_vkCreateEvent(void* d, const SemCreateAbi* ci, const void*, u64* out) {
    if (!d || !ci || ci->type != 10 || ci->next || !out) return VK_ERROR_INITIALIZATION_FAILED;
    return single_rpc(pntvk::Op::Event, wire::Event{handle_of(d), 0, 0, 0, wire::CreateEventObj, ci->flags}, out);
}
void VKAPI_CALL pnt_vkDestroyEvent(void* d, u64 e, const void*) {
    if (d && e) single_rpc(pntvk::Op::Event, wire::Event{handle_of(d), e, 0, 0, wire::DestroyEventObj, 0});
}
VkResult VKAPI_CALL pnt_vkGetEventStatus(void* d, u64 e) {
    return single_rpc(pntvk::Op::Event, wire::Event{handle_of(d), e, 0, 0, wire::Status, 0});
}
VkResult VKAPI_CALL pnt_vkSetEvent(void* d, u64 e) {
    return single_rpc(pntvk::Op::Event, wire::Event{handle_of(d), e, 0, 0, wire::Set, 0});
}
VkResult VKAPI_CALL pnt_vkResetEvent(void* d, u64 e) {
    return single_rpc(pntvk::Op::Event, wire::Event{handle_of(d), e, 0, 0, wire::Reset, 0});
}
