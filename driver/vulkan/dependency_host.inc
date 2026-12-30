// VulkanDaemon synchronization2 dependencies and event objects.
struct EventState {
    u64 owner_device;
    VkEvent event;
    bool device_only;
};
HandleTable<EventState> events;

i32 event_rpc(wire::Reader r, std::vector<u8>& out) {
    wire::Event e{};
    if (!r.get(e) || r.left) return -1;
    auto dev = devices.get(e.device);
    if (!dev) return -1;
    if (e.op == wire::CreateEventObj) {
        if (e.flags && (!dev->fn.set_event || e.flags != VK_EVENT_CREATE_DEVICE_ONLY_BIT)) return -1;
        VkEventCreateInfo ci{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO, nullptr, e.flags};
        auto st = std::make_shared<EventState>();
        st->owner_device = e.device;
        st->device_only = !!e.flags;
        auto rc = vkCreateEvent(dev->device, &ci, nullptr, &st->event);
        if (rc) return reply(out, rc);
        u64 h = events.insert(st);
        if (!h) vkDestroyEvent(dev->device, st->event, nullptr);
        return reply(out, h ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY, h);
    }
    auto st = events.get(e.handle);
    if (!st || st->owner_device != e.device) return -1;
    if (e.op == wire::DestroyEventObj) {
        events.erase(e.handle);
        vkDestroyEvent(dev->device, st->event, nullptr);
        return reply(out, VK_SUCCESS);
    }
    if (e.op == wire::ResetCmd) {
        auto cs = command_buffers.get(e.cmd);
        if (!cs || cs->owner_device != e.device || !dev->fn.reset_event || cs->active_rp) return -1;
        dev->fn.reset_event(cs->cmd, st->event, e.stage);
        return reply(out, VK_SUCCESS);
    }
    if (st->device_only) return -1;
    if (e.op == wire::Status) return reply(out, vkGetEventStatus(dev->device, st->event));
    if (e.op == wire::Set) return reply(out, vkSetEvent(dev->device, st->event));
    if (e.op == wire::Reset) return reply(out, vkResetEvent(dev->device, st->event));
    return -1;
}

i32 dependency_rpc(wire::Reader r, std::vector<u8>& out) {
    wire::Dependency h{};
    if (!r.get(h) || !h.count || h.count > r.left / sizeof(wire::Barriers) ||
        (h.operation != wire::WaitCmd && h.count != 1)) return -1;
    auto dev = devices.get(h.device);
    auto cs = command_buffers.get(h.cmd);
    if (!dev || !dev->fn.barrier || !cs || cs->owner_device != h.device || cs->active_rp) return -1;
    struct Storage {
        std::vector<VkMemoryBarrier2> memory;
        std::vector<VkBufferMemoryBarrier2> buffers;
        std::vector<VkImageMemoryBarrier2> images;
    };
    std::vector<Storage> storage(h.count);
    std::vector<VkDependencyInfo> deps(h.count);
    std::vector<VkEvent> handles(h.count);
    std::vector<PendingLayoutOp> layouts;
    auto family = [&](u32 f) { return f == VK_QUEUE_FAMILY_IGNORED || f == dev->queue_family; };
    for (u32 i = 0; i < h.count; ++i) {
        wire::Barriers b{};
        if (!r.get(b) || u64(b.memory) * sizeof(wire::Memory) + u64(b.buffers) * sizeof(wire::Buffer) +
            u64(b.images) * sizeof(wire::Image) > r.left) return -1;
        if (h.operation != wire::Barrier) {
            auto e = events.get(b.event);
            if (!e || e->owner_device != h.device || b.flags) return -1;
            handles[i] = e->event;
        } else if (b.event || (b.flags & ~VK_DEPENDENCY_BY_REGION_BIT)) return -1;
        auto& s = storage[i];
        for (u32 j = 0; j < b.memory; ++j) {
            wire::Memory m{};
            if (!r.get(m)) return -1;
            s.memory.push_back({VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr,
                                m.src_stage, m.src_access, m.dst_stage, m.dst_access});
        }
        for (u32 j = 0; j < b.buffers; ++j) {
            wire::Buffer a{};
            if (!r.get(a) || !family(a.src_family) || !family(a.dst_family)) return -1;
            auto buf = buffers.get(a.handle);
            if (!buf || buf->owner_device != h.device || !a.size || a.offset >= buf->size ||
                (a.size != VK_WHOLE_SIZE && a.size > buf->size - a.offset)) return -1;
            auto& m = a.masks;
            s.buffers.push_back({VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, nullptr,
                                 m.src_stage, m.src_access, m.dst_stage, m.dst_access,
                                 a.src_family, a.dst_family, buf->buffer, a.offset, a.size});
        }
        for (u32 j = 0; j < b.images; ++j) {
            wire::Image a{};
            if (!r.get(a) || !family(a.src_family) || !family(a.dst_family)) return -1;
            auto img = images.get(a.handle);
            if (!img || img->owner_device != h.device || !a.aspects || !a.levels || !a.layers ||
                a.mip >= img->levels || a.layer >= img->layers ||
                (a.levels != VK_REMAINING_MIP_LEVELS && a.levels > img->levels - a.mip) ||
                (a.layers != VK_REMAINING_ARRAY_LAYERS && a.layers > img->layers - a.layer)) return -1;
            auto& m = a.masks;
            auto old = static_cast<VkImageLayout>(a.old_layout);
            auto next = static_cast<VkImageLayout>(a.new_layout);
            if (old == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
                m.src_stage |= VK_PIPELINE_STAGE_2_TRANSFER_BIT;
                m.src_access |= VK_ACCESS_2_TRANSFER_READ_BIT;
            }
            if (next == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
                m.dst_stage |= VK_PIPELINE_STAGE_2_TRANSFER_BIT;
                m.dst_access |= VK_ACCESS_2_TRANSFER_READ_BIT;
            }
            s.images.push_back({VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, nullptr,
                                m.src_stage, m.src_access, m.dst_stage, m.dst_access,
                                sanitize_layout(old), sanitize_layout(next), a.src_family, a.dst_family, img->image,
                                {a.aspects, a.mip, a.levels, a.layer, a.layers}});
            if (img->swapchain_id && old != next && h.operation != wire::SetCmd)
                layouts.push_back({a.handle, sanitize_layout(next)});
        }
        deps[i] = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, nullptr, b.flags, b.memory, s.memory.data(),
                   b.buffers, s.buffers.data(), b.images, s.images.data()};
    }
    if (r.left) return -1;
    switch (h.operation) {
    case wire::Barrier: dev->fn.barrier(cs->cmd, deps.data()); break;
    case wire::SetCmd: dev->fn.set_event(cs->cmd, handles[0], deps.data()); break;
    case wire::WaitCmd: dev->fn.wait_events(cs->cmd, h.count, handles.data(), deps.data()); break;
    default: return -1;
    }
    cs->pending_layouts.insert(cs->pending_layouts.end(), layouts.begin(), layouts.end());
    return reply(out, VK_SUCCESS);
}
