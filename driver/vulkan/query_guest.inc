struct QueryCreateAbi { u32 type; const void* next; u32 flags, kind, count, statistics; };

VkResult VKAPI_CALL pnt_vkCreateQueryPool(void* d, const QueryCreateAbi* ci, const void*, u64* pool) {
    if (!d || !ci || ci->type != 11 || ci->next || !pool) return VK_ERROR_INITIALIZATION_FAILED;
    wire::Query q{};
    q.device = handle_of(d);
    q.op = wire::Create;
    q.flags = ci->flags;
    q.count = ci->count;
    q.type = ci->kind;
    q.statistics = ci->statistics;
    return single_rpc(pntvk::Op::QueryPool, q, pool);
}
void VKAPI_CALL pnt_vkDestroyQueryPool(void* d, u64 pool, const void*) {
    if (!d || !pool) return;
    wire::Query q{handle_of(d), pool};
    q.op = wire::Destroy;
    single_rpc(pntvk::Op::QueryPool, q);
}
void VKAPI_CALL pnt_vkResetQueryPool(void* d, u64 pool, u32 first, u32 count) {
    if (!d || !pool) return;
    wire::Query q{handle_of(d), pool};
    q.op = wire::HostReset;
    q.first = first;
    q.count = count;
    single_rpc(pntvk::Op::QueryPool, q);
}

void record_query(void* cmd, u32 op, u64 pool, u32 first, u32 count = 1, u32 flags = 0,
                  u64 stage = 0, u64 buffer = 0, u64 offset = 0, u64 stride = 0) {
    auto* c = static_cast<DispatchableObject*>(cmd);
    if (!c) return;
    wire::Query q{c->owner_device, pool, c->remote_handle, buffer, offset, stride, stage, op, first, count, flags};
    if (single_rpc(pntvk::Op::QueryPool, q) != VK_SUCCESS) c->recording_error = true;
}
void VKAPI_CALL pnt_vkCmdResetQueryPool(void* cmd, u64 pool, u32 first, u32 count) {
    record_query(cmd, wire::CmdReset, pool, first, count);
}
void VKAPI_CALL pnt_vkCmdBeginQuery(void* cmd, u64 pool, u32 index, u32 flags) {
    record_query(cmd, wire::Begin, pool, index, 1, flags);
}
void VKAPI_CALL pnt_vkCmdEndQuery(void* cmd, u64 pool, u32 index) {
    record_query(cmd, wire::End, pool, index);
}
void VKAPI_CALL pnt_vkCmdWriteTimestamp(void* cmd, u32 stage, u64 pool, u32 index) {
    record_query(cmd, wire::Timestamp, pool, index, 1, 0, stage);
}
void VKAPI_CALL pnt_vkCmdWriteTimestamp2(void* cmd, u64 stage, u64 pool, u32 index) {
    record_query(cmd, wire::Timestamp2, pool, index, 1, 0, stage);
}
void VKAPI_CALL pnt_vkCmdCopyQueryPoolResults(void* cmd, u64 pool, u32 first, u32 count,
                                             u64 buffer, u64 offset, u64 stride, u32 flags) {
    record_query(cmd, wire::Copy, pool, first, count, flags, 0, buffer, offset, stride);
}

VkResult VKAPI_CALL pnt_vkGetQueryPoolResults(void* d, u64 pool, u32 first, u32 count, size_t size,
                                             void* data, u64 stride, u32 flags) {
    constexpr VkResult not_ready = 1;
    if (!d || !pool || !count || !data || (flags & ~15u)) return VK_ERROR_INITIALIZATION_FAILED;
    wire::Query q{handle_of(d), pool};
    q.op = wire::Describe;
    q.first = first;
    q.count = count;
    q.flags = flags;
    u64 words = 0;
    auto rc = single_rpc(pntvk::Op::QueryPool, q, &words);
    if (rc) return rc;
    if (!words || words > 11) return VK_ERROR_DEVICE_LOST;
    const u32 width = flags & 1 ? 8 : 4;
    const u32 pitch = width * (words + 1);
    const u32 bytes = width * (words + !!(flags & 4));
    if (stride % width || size < bytes || (count > 1 && (stride < bytes || stride > (size - bytes) / (count - 1))))
        return VK_ERROR_INITIALIZATION_FAILED;
    auto* client = get_client();
    if (!client) return VK_ERROR_DEVICE_LOST;
    q.op = wire::Results;
    std::vector<pntvk::u8> buf;
    VkResult overall = VK_SUCCESS;
    for (u32 pos = 0; pos < count; pos += q.count) {
        q.first = first + pos;
        q.count = std::min<u32>(count - pos, (pntvk::kMaxQueryBytes - sizeof(wire::Result)) / pitch);
        buf.resize(sizeof(wire::Result) + pitch * q.count);
        for (;;) {
            u32 n = 0;
            if (!client->query(pntvk::Op::QueryPool, &q, sizeof(q), buf.data(), buf.size(), &n) || n != buf.size())
                return VK_ERROR_DEVICE_LOST;
            wire::Result rep{};
            std::memcpy(&rep, buf.data(), sizeof(rep));
            if (rep.value != words) return VK_ERROR_DEVICE_LOST;
            if (rep.result == VK_SUCCESS) break;
            if (rep.result != not_ready) return rep.result;
            if (!(flags & 2)) { overall = not_ready; break; }
            Sleep(1); // WAIT_BIT, outside the control socket lock
        }
        for (u32 i = 0; i < q.count; ++i) {
            auto* dst = static_cast<pntvk::u8*>(data) + (pos + i) * stride;
            const auto* src = buf.data() + sizeof(wire::Result) + i * pitch;
            u64 available = 0;
            std::memcpy(&available, src + width * words, width);
            if (available || (flags & 8)) std::memcpy(dst, src, width * words);
            if (flags & 4) std::memcpy(dst + width * words, src + width * words, width);
        }
    }
    return overall;
}
