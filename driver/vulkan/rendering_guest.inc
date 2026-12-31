// Windows pointers end here. Clear values are untyped bits including depth/stencil.
struct AttachmentAbi {
    u32 type;
    const void* next;
    u64 view;
    u32 layout, mode;
    u64 resolve;
    u32 resolve_layout, load, store, clear[4];
};
struct RenderingAbi {
    u32 type;
    const void* next;
    u32 flags;
    VkRect2DAbi area;
    u32 layers, mask, count;
    const AttachmentAbi *colors, *depth, *stencil;
};
static_assert(sizeof(AttachmentAbi) == (sizeof(void*) == 8 ? 72 : 64));
static_assert(sizeof(RenderingAbi) == (sizeof(void*) == 8 ? 72 : 52));

bool encode_attachment(pntvk::RenderingAttachment& dst, const AttachmentAbi& src) {
    if (src.type != 1000044001 || src.next) return false;
    if (!src.view) return true;
    dst.view = src.view;
    dst.layout = src.layout;
    dst.mode = src.mode;
    if (src.mode) {
        dst.resolve = src.resolve;
        dst.resolve_layout = src.resolve_layout;
    }
    dst.load = src.load;
    dst.store = src.store;
    if (src.load == 1) std::memcpy(dst.clear, src.clear, sizeof(dst.clear));
    return true;
}

void VKAPI_CALL pnt_vkCmdBeginRendering(void* cmd, const RenderingAbi* info) {
    auto* c = static_cast<DispatchableObject*>(cmd);
    if (!c || c->recording_error) return;
    c->recording_error = true;
    if (!(c->enabled & pntvk::kRendering) || !info || info->type != 1000044000 || info->next ||
        info->flags || info->mask || info->count > pntvk::kColors || (info->count && !info->colors)) return;
    pntvk::RenderingReq q{c->owner_device, c->remote_handle, info->area.offset.x, info->area.offset.y,
        info->area.extent.width, info->area.extent.height, info->layers, info->count,
        !!info->depth, !!info->stencil, {}, {}};
    for (u32 i = 0; i < q.count; ++i)
        if (!encode_attachment(q.colors[i], info->colors[i])) return;
    if (info->depth && !encode_attachment(q.ds[0], *info->depth)) return;
    if (info->stencil && !encode_attachment(q.ds[1], *info->stencil)) return;
    c->recording_error = single_rpc(pntvk::Op::CmdBeginRendering, q) != VK_SUCCESS;
}

void VKAPI_CALL pnt_vkCmdEndRendering(void* cmd) {
    auto* c = static_cast<DispatchableObject*>(cmd);
    if (!c) return;
    pntvk::DestroyResourceReq q{c->owner_device, c->remote_handle};
    if (!(c->enabled & pntvk::kRendering) || single_rpc(pntvk::Op::CmdEndRendering, q) != VK_SUCCESS)
        c->recording_error = true;
}

void set_dynamic(void* cmd, u32 state, u32 faces, u32 value, const float* constants = nullptr) {
    auto* c = static_cast<DispatchableObject*>(cmd);
    if (!c) return;
    pntvk::DynamicReq q{c->owner_device, c->remote_handle, state, faces, value, 0, {}};
    if (constants) std::memcpy(q.constants, constants, sizeof(q.constants));
    if ((state == 4 && !constants) || single_rpc(pntvk::Op::CmdDynamicState, q) != VK_SUCCESS)
        c->recording_error = true;
}

void VKAPI_CALL pnt_vkCmdSetBlendConstants(void* cmd, const float* values) { set_dynamic(cmd, 4, 0, 0, values); }
void VKAPI_CALL pnt_vkCmdSetStencilCompareMask(void* cmd, u32 faces, u32 mask) { set_dynamic(cmd, 6, faces, mask); }
void VKAPI_CALL pnt_vkCmdSetStencilWriteMask(void* cmd, u32 faces, u32 mask) { set_dynamic(cmd, 7, faces, mask); }
void VKAPI_CALL pnt_vkCmdSetStencilReference(void* cmd, u32 faces, u32 ref) { set_dynamic(cmd, 8, faces, ref); }
