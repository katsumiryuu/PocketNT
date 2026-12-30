// VulkanDaemon query pools. Host waits are split into availability probes so
// commands behind a pending timeline can still be unblocked by the guest.
struct QueryState {
    u64 owner_device;
    VkQueryPool pool;
    u32 type, count, words;
};
HandleTable<QueryState> queries;

i32 query_pool(wire::Reader r, std::vector<u8>& out) {
    wire::Query q{};
    if (!r.get(q) || r.left) return -1;
    auto dev = devices.get(q.device);
    if (!dev) return -1;
    if (q.op == wire::Create) {
        if (!q.count || q.type > VK_QUERY_TYPE_TIMESTAMP || q.flags) return -1;
        if (q.type == VK_QUERY_TYPE_TIMESTAMP && !dev->timestamp_bits) return reply(out, VK_ERROR_FEATURE_NOT_PRESENT);
        if (q.type == VK_QUERY_TYPE_PIPELINE_STATISTICS &&
            (!dev->statistics || !q.statistics || (q.statistics & ~0x7ffu))) return reply(out, VK_ERROR_FEATURE_NOT_PRESENT);
        VkQueryPoolCreateInfo ci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0,
                                 static_cast<VkQueryType>(q.type), q.count, q.statistics};
        auto st = std::make_shared<QueryState>();
        auto result = vkCreateQueryPool(dev->device, &ci, nullptr, &st->pool);
        if (result != VK_SUCCESS) return reply(out, result);
        st->owner_device = q.device;
        st->type = q.type;
        st->count = q.count;
        st->words = q.type == VK_QUERY_TYPE_PIPELINE_STATISTICS ? __builtin_popcount(q.statistics) : 1;
        u64 h = queries.insert(st);
        if (!h) vkDestroyQueryPool(dev->device, st->pool, nullptr);
        return reply(out, h ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY, h);
    }
    auto pool = queries.get(q.pool);
    if (!pool || pool->owner_device != q.device) return -1;
    if (q.op == wire::Destroy) {
        queries.erase(q.pool);
        vkDestroyQueryPool(dev->device, pool->pool, nullptr);
        return reply(out, VK_SUCCESS);
    }
    if (!q.count || q.first >= pool->count || q.count > pool->count - q.first) return -1;
    if (q.op == wire::HostReset) {
        if (!dev->fn.reset) return -1;
        dev->fn.reset(dev->device, pool->pool, q.first, q.count);
        return reply(out, VK_SUCCESS);
    }
    const bool timestamp = pool->type == VK_QUERY_TYPE_TIMESTAMP;
    const u32 width = (q.flags & VK_QUERY_RESULT_64_BIT) ? 8 : 4;
    const u32 bytes = width * (pool->words + !!(q.flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT));
    if (q.op == wire::Results || q.op == wire::Describe || q.op == wire::Copy) {
        if ((q.flags & ~15u) || (timestamp && (q.flags & VK_QUERY_RESULT_PARTIAL_BIT))) return -1;
        if (q.op == wire::Describe) return reply(out, VK_SUCCESS, pool->words);
        if (q.op == wire::Results) {
            const u32 pitch = width * (pool->words + 1);
            if (q.count > (kMaxQueryBytes - sizeof(wire::Result)) / pitch) return -1;
            auto flags = (q.flags | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) & ~VK_QUERY_RESULT_WAIT_BIT;
            if (q.flags & VK_QUERY_RESULT_WAIT_BIT) flags &= ~VK_QUERY_RESULT_PARTIAL_BIT;
            out.resize(sizeof(wire::Result) + pitch * q.count);
            auto rc = vkGetQueryPoolResults(dev->device, pool->pool, q.first, q.count, pitch * q.count,
                                            out.data() + sizeof(wire::Result), pitch, flags);
            wire::Result rep{rc, 0, pool->words};
            std::memcpy(out.data(), &rep, sizeof(rep));
            return 0;
        }
    }
    auto cs = command_buffers.get(q.cmd);
    if (!cs || cs->owner_device != q.device) return -1;
    auto& active = cs->active_queries[pool->type];
    switch (q.op) {
    case wire::CmdReset:
        if (cs->active_rp || (active.first == q.pool && active.second >= q.first && active.second - q.first < q.count))
            return -1;
        vkCmdResetQueryPool(cs->cmd, pool->pool, q.first, q.count);
        break;
    case wire::Begin:
        if (timestamp || active.first || (q.flags && (q.flags != VK_QUERY_CONTROL_PRECISE_BIT ||
            pool->type != VK_QUERY_TYPE_OCCLUSION || !dev->precise))) return -1;
        active = {q.pool, q.first};
        vkCmdBeginQuery(cs->cmd, pool->pool, q.first, q.flags);
        break;
    case wire::End:
        if (timestamp || active.first != q.pool || active.second != q.first) return -1;
        active = {};
        vkCmdEndQuery(cs->cmd, pool->pool, q.first);
        break;
    case wire::Timestamp:
    case wire::Timestamp2:
        if (!timestamp || !dev->timestamp_bits || !q.stage || (q.stage & (q.stage - 1))) return -1;
        if (q.op == wire::Timestamp2) {
            if (!dev->fn.timestamp) return -1;
            dev->fn.timestamp(cs->cmd, q.stage, pool->pool, q.first);
        } else {
            if (q.stage > UINT32_MAX) return -1;
            vkCmdWriteTimestamp(cs->cmd, static_cast<VkPipelineStageFlagBits>(q.stage), pool->pool, q.first);
        }
        break;
    case wire::Copy: {
        auto buf = buffers.get(q.buffer);
        if (cs->active_rp || !buf || buf->owner_device != q.device || !(buf->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
            q.offset % width || q.stride % width || q.offset > buf->size || bytes > buf->size - q.offset ||
            (q.count > 1 && (q.stride < bytes || q.stride > (buf->size - q.offset - bytes) / (q.count - 1)))) return -1;
        vkCmdCopyQueryPoolResults(cs->cmd, pool->pool, q.first, q.count, buf->buffer, q.offset, q.stride, q.flags);
        break;
    }
    default: return -1;
    }
    return reply(out, VK_SUCCESS);
}
