// VulkanDaemon members. The kernel serializes control RPCs. Never wait for a future
// signal here: return VK_TIMEOUT and let the caller retry outside the IPC lock.
static i32 reply(std::vector<u8>& out, VkResult result, u64 value = 0) {
    wire::Result r{result, 0, value};
    out.resize(sizeof(r));
    std::memcpy(out.data(), &r, sizeof(r));
    return 0;
}

i32 timeline_rpc(Op op, wire::Reader r, std::vector<u8>& out) {
    if (op == Op::TimelineWait) {
        wire::SemWait w{};
        if (!r.get(w) || !w.count || w.any > 1 || w.count != r.left / sizeof(wire::WaitPair)) return -1;
        auto dev = devices.get(w.device);
        if (!dev || !dev->fn.wait) return -1;
        std::vector<VkSemaphore> sem(w.count);
        std::vector<u64> values(w.count);
        for (u32 i = 0; i < w.count; ++i) {
            wire::WaitPair p{};
            if (!r.get(p)) return -1;
            auto s = semaphores.get(p.semaphore);
            if (!s || s->owner_device != w.device || !s->timeline) return -1;
            sem[i] = s->semaphore;
            values[i] = p.value;
        }
        if (r.left) return -1;
        VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, w.any, w.count, sem.data(), values.data()};
        return reply(out, dev->fn.wait(dev->device, &info, 0));
    }
    wire::SemValue p{};
    if (!r.get(p) || r.left) return -1;
    auto dev = devices.get(p.device);
    auto s = semaphores.get(p.semaphore);
    if (!dev || !dev->fn.counter || !s || s->owner_device != p.device || !s->timeline) return -1;
    u64 value = 0;
    auto result = dev->fn.counter(dev->device, s->semaphore, &value);
    if (op == Op::TimelineCounter || result != VK_SUCCESS) return reply(out, result, value);
    if (p.value <= value) return -1;
    VkSemaphoreSignalInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, s->semaphore, p.value};
    return reply(out, dev->fn.signal(dev->device, &info));
}

void apply_layouts(const CommandBufferState& cs) {
    for (const auto& layout : cs.pending_layouts) {
        auto img = images.get(layout.image);
        if (!img || !img->swapchain_id) continue;
        auto sw = swapchains.get(img->swapchain_id);
        if (sw && img->swapchain_index < sw->image_layouts.size())
            sw->image_layouts[img->swapchain_index] = layout.layout;
    }
}

// Build all backing arrays before submitting. A malformed last record must not
// execute an earlier submit or signal the fence.
i32 submit_batch(wire::Reader r, std::vector<u8>& out) {
    wire::Batch b{};
    if (!r.get(b) || b.sync2 > 1 || b.count > r.left / sizeof(wire::Submit)) return -1;
    auto dev = devices.get(b.device);
    if (!dev || (b.sync2 && !dev->fn.submit)) return -1;
    VkFence fence{};
    if (b.fence) {
        auto f = fences.get(b.fence);
        if (!f || f->owner_device != b.device) return -1;
        fence = f->fence;
    }
    struct Storage {
        std::vector<VkSemaphore> wait, signal;
        std::vector<u64> wait_values, signal_values;
        std::vector<VkPipelineStageFlags> stages;
        std::vector<VkCommandBuffer> cmds;
        VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        std::vector<VkSemaphoreSubmitInfo> wait2, signal2;
        std::vector<VkCommandBufferSubmitInfo> cmds2;
    };
    std::vector<Storage> storage(b.count);
    std::vector<VkSubmitInfo> legacy(b.count);
    std::vector<VkSubmitInfo2> modern(b.count);
    std::vector<std::shared_ptr<CommandBufferState>> submitted;
    for (u32 i = 0; i < b.count; ++i) {
        wire::Submit h{};
        if (!r.get(h) || h.timeline > 3 ||
            (u64(h.waits) + h.signals) * sizeof(wire::Semaphore) + u64(h.commands) * sizeof(wire::Cmd) > r.left) return -1;
        auto& s = storage[i];
        bool timeline = false;
        auto read_semaphores = [&](u32 count, bool wait) {
            for (u32 k = 0; k < count; ++k) {
                wire::Semaphore p{};
                if (!r.get(p)) return false;
                auto sem = semaphores.get(p.handle);
                if (!sem || sem->owner_device != b.device) return false;
                timeline |= sem->timeline;
                if (b.sync2) {
                    (wait ? s.wait2 : s.signal2).push_back({VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                        nullptr, sem->semaphore, p.value, p.stage, 0});
                } else {
                    if (sem->timeline && !(h.timeline & (wait ? 1u : 2u))) return false;
                    (wait ? s.wait : s.signal).push_back(sem->semaphore);
                    (wait ? s.wait_values : s.signal_values).push_back(p.value);
                    if (wait) {
                        if (p.stage > UINT32_MAX || (!p.stage && !dev->fn.submit)) return false;
                        s.stages.push_back(static_cast<u32>(p.stage));
                    }
                }
            }
            return true;
        };
        if (!read_semaphores(h.waits, true) || !read_semaphores(h.signals, false)) return -1;
        for (u32 k = 0; k < h.commands; ++k) {
            wire::Cmd c{};
            if (!r.get(c) || c.mask > 1) return -1;
            auto cs = command_buffers.get(c.handle);
            if (!cs || cs->owner_device != b.device) return -1;
            auto pool = command_pools.get(cs->pool_handle);
            if (!pool || cs->pool_gen != pool->reset_gen) return -1;
            submitted.push_back(cs);
            if (b.sync2) s.cmds2.push_back({VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cs->cmd, c.mask});
            else s.cmds.push_back(cs->cmd);
        }
        if (b.sync2) {
            modern[i] = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, h.waits, s.wait2.data(),
                         h.commands, s.cmds2.data(), h.signals, s.signal2.data()};
        } else {
            s.timeline = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr,
                          h.waits, s.wait_values.data(), h.signals, s.signal_values.data()};
            legacy[i] = {VK_STRUCTURE_TYPE_SUBMIT_INFO, timeline ? &s.timeline : nullptr, h.waits, s.wait.data(),
                         s.stages.data(), h.commands, s.cmds.data(), h.signals, s.signal.data()};
        }
    }
    if (r.left) return -1;
    auto result = b.sync2 ? dev->fn.submit(dev->queue, b.count, modern.data(), fence)
                          : vkQueueSubmit(dev->queue, b.count, legacy.data(), fence);
    if (result == VK_SUCCESS) for (const auto& cs : submitted) apply_layouts(*cs);
    return reply(out, result);
}
