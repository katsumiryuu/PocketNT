struct SpecMapAbi { u32 id, offset; size_t size; };
struct SpecAbi { u32 count; const SpecMapAbi* entries; size_t size; const void* data; };
struct ComputeAbi {
    u32 type; const void* next; u32 flags;
    VkPipelineShaderStageCreateInfoAbi stage;
    u64 layout, base; int32_t index;
};
struct BufferViewAbi { u32 type; const void* next; u32 flags; u64 buffer; u32 format; u64 offset, range; };
static_assert(sizeof(SpecAbi) == (sizeof(void*) == 8 ? 32 : 16));
static_assert(sizeof(ComputeAbi) == (sizeof(void*) == 8 ? 96 : 72));
static_assert(sizeof(BufferViewAbi) == (sizeof(void*) == 8 ? 56 : 48));

VkResult VKAPI_CALL pnt_vkCreateComputePipelines(void* device, u64 cache, u32 count, const ComputeAbi* infos,
                                                const void*, u64* out) {
    if (!device || !count || !infos || !out || cache) return VK_ERROR_INITIALIZATION_FAILED;
    for (u32 i=0; i<count; ++i) out[i]=0;
    for (u32 i=0; i<count; ++i) {
        const auto& ci=infos[i];
        const auto& s=ci.stage;
        if (ci.type!=29 || ci.next || ci.flags || s.sType!=18 || s.pNext || s.flags || s.stage!=32 ||
            !s.module || !ci.layout || !s.pName) return VK_ERROR_FEATURE_NOT_PRESENT;
        const auto* sp=static_cast<const SpecAbi*>(s.pSpecializationInfo);
        u32 len=0;
        while (len<256 && s.pName[len]) ++len;
        if (!len || len==256 || (sp && (sp->count>256 || sp->size>32768 ||
            (sp->count && !sp->entries) || (sp->size && !sp->data)))) return VK_ERROR_INITIALIZATION_FAILED;
        wire::Writer w;
        wire::Compute q{handle_of(device),ci.layout,s.module,0,0,wire::PipelineCreate,len,
                        sp ? sp->count : 0,sp ? u32(sp->size) : 0};
        w.put(q);
        for (u32 j=0;j<len;++j) w.put(s.pName[j]);
        for (u32 j=0;j<q.y;++j) {
            auto e=sp->entries[j];
            if (!e.size || e.offset>=q.z || e.size>q.z-e.offset) return VK_ERROR_INITIALIZATION_FAILED;
            w.put(wire::SpecEntry{e.id,e.offset,u32(e.size)});
        }
        for (u32 j=0;j<q.z;++j) w.put(static_cast<const unsigned char*>(sp->data)[j]);
        auto rc=rpc(pntvk::Op::Compute,w,out+i);
        if (rc) return rc;
    }
    return VK_SUCCESS;
}
void dispatch(void* cmd, u64 buffer, u64 offset, u32 x, u32 y, u32 z, u32 op) {
    auto* c=static_cast<DispatchableObject*>(cmd);
    if (!c) return;
    wire::Compute q{c->owner_device,c->remote_handle,buffer,offset,0,op,x,y,z};
    if (single_rpc(pntvk::Op::Compute,q)) c->recording_error=true;
}
void VKAPI_CALL pnt_vkCmdDispatch(void* cmd,u32 x,u32 y,u32 z) { dispatch(cmd,0,0,x,y,z,wire::Dispatch); }
void VKAPI_CALL pnt_vkCmdDispatchIndirect(void* cmd,u64 b,u64 off) { dispatch(cmd,b,off,0,0,0,wire::Indirect); }
VkResult VKAPI_CALL pnt_vkCreateBufferView(void* d,const BufferViewAbi* ci,const void*,u64* out) {
    if (!d || !ci || ci->type!=13 || ci->next || ci->flags || !out) return VK_ERROR_INITIALIZATION_FAILED;
    *out=0;
    wire::Compute q{handle_of(d),0,ci->buffer,ci->offset,ci->range,wire::ViewCreate,ci->format,0,0};
    return single_rpc(pntvk::Op::Compute,q,out);
}
void VKAPI_CALL pnt_vkDestroyBufferView(void* d,u64 v,const void*) {
    if (d && v) single_rpc(pntvk::Op::Compute,wire::Compute{handle_of(d),v,0,0,0,wire::ViewDestroy,0,0,0});
}
