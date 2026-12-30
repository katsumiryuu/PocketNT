// Windows ABI only. The daemon receives wire records, never these pointers.
struct SemCreateAbi { u32 type; const void* next; u32 flags; };
struct SemTypeAbi { u32 type; const void* next; u32 kind; u64 initial; };
struct SignalAbi { u32 type; const void* next; u64 semaphore, value; };
struct WaitAbi { u32 type; const void* next; u32 flags, count; const u64 *sems, *values; };
struct TimelineSubmitAbi { u32 type; const void* next; u32 waits; const u64* wait; u32 signals; const u64* signal; };
struct SemSubmitAbi { u32 type; const void* next; u64 semaphore, value, stage; u32 index; };
struct CmdSubmitAbi { u32 type; const void* next; void* cmd; u32 mask; };
struct Submit2Abi {
    u32 type; const void* next; u32 flags, waits; const SemSubmitAbi* wait;
    u32 commands; const CmdSubmitAbi* cmd; u32 signals; const SemSubmitAbi* signal;
};
static_assert(sizeof(SemTypeAbi) == (sizeof(void*) == 8 ? 32 : 24));
static_assert(sizeof(SemSubmitAbi) == (sizeof(void*) == 8 ? 48 : 40));
static_assert(sizeof(Submit2Abi) == (sizeof(void*) == 8 ? 64 : 36));

VkResult rpc(pntvk::Op op, const wire::Writer& msg, u64* value = nullptr) {
    auto* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    wire::Result rep{};
    u32 n = 0;
    if (!c->query(op, msg.bytes.data(), static_cast<u32>(msg.bytes.size()), &rep, sizeof(rep), &n) || n != sizeof(rep))
        return c->is_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_INITIALIZATION_FAILED;
    if (value && rep.result == VK_SUCCESS) *value = rep.value;
    return rep.result;
}
template<class T> VkResult single_rpc(pntvk::Op op, const T& record, u64* value = nullptr) {
    wire::Writer msg;
    if (!msg.put(record)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    return rpc(op, msg, value);
}

VkResult VKAPI_CALL pnt_vkCreateSemaphore(void* device, const SemCreateAbi* ci, const void*, u64* out) {
    if (!device || !ci || !out || ci->flags) return VK_ERROR_INITIALIZATION_FAILED;
    wire::SemCreate req{handle_of(device), 0, 0, 0};
    if (ci->next) {
        const auto* t = static_cast<const SemTypeAbi*>(ci->next);
        if (t->type != 1000207002 || t->next || t->kind > 1) return VK_ERROR_FEATURE_NOT_PRESENT;
        req.timeline = t->kind;
        if (t->kind && !(static_cast<DispatchableObject*>(device)->enabled & pntvk::kTimeline))
            return VK_ERROR_FEATURE_NOT_PRESENT;
        if (t->kind) req.initial = t->initial;
    }
    auto* c = get_client();
    u32 n = 0;
    return c && c->query(pntvk::Op::CreateSemaphore, &req, sizeof(req), out, sizeof(*out), &n) && n == sizeof(*out)
        ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}
VkResult VKAPI_CALL pnt_vkGetSemaphoreCounterValue(void* d, u64 s, u64* value) {
    if (!d || !s || !value) return VK_ERROR_INITIALIZATION_FAILED;
    return single_rpc(pntvk::Op::TimelineCounter, wire::SemValue{handle_of(d), s, 0}, value);
}
VkResult VKAPI_CALL pnt_vkSignalSemaphore(void* d, const SignalAbi* s) {
    if (!d || !s || s->type != 1000207005 || s->next) return VK_ERROR_INITIALIZATION_FAILED;
    return single_rpc(pntvk::Op::TimelineSignal, wire::SemValue{handle_of(d), s->semaphore, s->value});
}
VkResult VKAPI_CALL pnt_vkWaitSemaphores(void* d, const WaitAbi* w, u64 timeout) {
    using namespace std::chrono;
    const auto start = steady_clock::now();
    if (!d || !w || w->type != 1000207004 || w->next || w->flags > 1 || !w->count || !w->sems || !w->values ||
        w->count > (pntvk::kMaxQueryBytes - sizeof(wire::SemWait)) / sizeof(wire::WaitPair))
        return VK_ERROR_INITIALIZATION_FAILED;
    wire::Writer msg;
    msg.put(wire::SemWait{handle_of(d), w->count, w->flags});
    for (u32 i = 0; i < w->count; ++i)
        if (!msg.put(wire::WaitPair{w->sems[i], w->values[i]})) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (;;) {
        auto rc = rpc(pntvk::Op::TimelineWait, msg);
        if (rc != VK_TIMEOUT) return rc;
        const u64 elapsed = duration_cast<nanoseconds>(steady_clock::now() - start).count();
        if (elapsed >= timeout) return VK_TIMEOUT;
        Sleep(timeout - elapsed >= 1000000 ? 1 : 0);
    }
}

VkResult queue_batch(void* q, u32 count, const VkSubmitInfoAbi* old, const Submit2Abi* modern, u64 fence, bool sync2) {
    if (!q || (count && !(old || modern)) || count > pntvk::kMaxQueryBytes / sizeof(wire::Submit))
        return VK_ERROR_INITIALIZATION_FAILED;
    if (sync2 && !(static_cast<DispatchableObject*>(q)->enabled & pntvk::kSync2)) return VK_ERROR_FEATURE_NOT_PRESENT;
    wire::Writer msg;
    const u64 device = handle_of(q);
    msg.put(wire::Batch{device, fence, count, sync2});
    for (u32 i = 0; i < count; ++i) {
        const auto* a = old ? &old[i] : nullptr;
        const auto* b = modern ? &modern[i] : nullptr;
        const TimelineSubmitAbi* t = nullptr;
        wire::Submit h{};
        if (a) {
            if (a->sType != 4 || (a->waitSemaphoreCount && (!a->pWaitSemaphores || !a->pWaitDstStageMask)) ||
                (a->signalSemaphoreCount && !a->pSignalSemaphores) || (a->commandBufferCount && !a->pCommandBuffers))
                return VK_ERROR_INITIALIZATION_FAILED;
            t = static_cast<const TimelineSubmitAbi*>(a->pNext);
            h = {a->waitSemaphoreCount, a->commandBufferCount, a->signalSemaphoreCount, 0};
            if (t) {
                if (t->type != 1000207003 || t->next ||
                    (t->waits && (t->waits != h.waits || !t->wait)) ||
                    (t->signals && (t->signals != h.signals || !t->signal))) return VK_ERROR_INITIALIZATION_FAILED;
                // A binary-only side may legitimately omit its value array.
                h.timeline = (t->waits ? 1u : 0u) | (t->signals ? 2u : 0u);
            }
        } else {
            if (b->type != 1000314004 || b->next || b->flags || (b->waits && !b->wait) ||
                (b->signals && !b->signal) || (b->commands && !b->cmd)) return VK_ERROR_INITIALIZATION_FAILED;
            h = {b->waits, b->commands, b->signals, 0};
        }
        if (!msg.put(h) || (u64(h.waits) + h.signals) * sizeof(wire::Semaphore) +
            u64(h.commands) * sizeof(wire::Cmd) > pntvk::kMaxQueryBytes - msg.bytes.size()) return VK_ERROR_OUT_OF_HOST_MEMORY;
        for (bool wait : {true, false}) {
            for (u32 j = 0; j < (wait ? h.waits : h.signals); ++j) {
                wire::Semaphore sem{};
                if (a) {
                    sem.handle = (wait ? a->pWaitSemaphores : a->pSignalSemaphores)[j];
                    sem.value = (h.timeline & (wait ? 1u : 2u)) ? (wait ? t->wait : t->signal)[j] : 0;
                    sem.stage = wait ? a->pWaitDstStageMask[j] : 0;
                } else {
                    const auto& s = (wait ? b->wait : b->signal)[j];
                    if (s.type != 1000314005 || s.next || s.index) return VK_ERROR_INITIALIZATION_FAILED;
                    sem = {s.semaphore, s.value, s.stage};
                }
                if (!sem.handle || !msg.put(sem)) return VK_ERROR_INITIALIZATION_FAILED;
            }
        }
        for (u32 j = 0; j < h.commands; ++j) {
            if (b && (b->cmd[j].type != 1000314006 || b->cmd[j].next || b->cmd[j].mask > 1))
                return VK_ERROR_INITIALIZATION_FAILED;
            auto* cmd = static_cast<DispatchableObject*>(a ? a->pCommandBuffers[j] : b->cmd[j].cmd);
            if (!cmd || cmd->owner_device != device || cmd->recording_error ||
                !msg.put(wire::Cmd{cmd->remote_handle, b ? b->cmd[j].mask : 0, 0})) return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    return rpc(pntvk::Op::SubmitBatch, msg);
}

VkResult VKAPI_CALL pnt_vkQueueSubmit(void* q, u32 count, const VkSubmitInfoAbi* infos, u64 fence) {
    return queue_batch(q, count, infos, nullptr, fence, false);
}
VkResult VKAPI_CALL pnt_vkQueueSubmit2(void* q, u32 count, const Submit2Abi* infos, u64 fence) {
    return queue_batch(q, count, nullptr, infos, fence, true);
}
