struct BufferViewState {
    u64 owner_device, buffer;
    VkBufferView view;
};
HandleTable<BufferViewState> buffer_views;

i32 compute_command(wire::Reader r, std::vector<u8>& out) {
    wire::Compute q{};
    if (!r.get(q) || (q.op!=wire::PipelineCreate && r.left)) return -1;
    auto d=devices.get(q.device);
    if (!d) return -1;
    if (q.op==wire::ViewDestroy) {
        auto v=buffer_views.get(q.object);
        if (!v || v->owner_device!=q.device) return -1;
        buffer_views.erase(q.object);
        vkDestroyBufferView(d->device,v->view,nullptr);
        return reply(out,VK_SUCCESS);
    }
    if (q.op==wire::ViewCreate) {
        auto b=buffers.get(q.resource);
        if (!b || b->owner_device!=q.device || !(b->usage & 12u) || !q.range || q.offset>=b->size ||
            q.offset%d->limits.minTexelBufferOffsetAlignment || (q.range!=VK_WHOLE_SIZE && q.range>b->size-q.offset) ||
            !q.x || q.x>VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) return -1;
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(d->gpu,VkFormat(q.x),&props);
        if ((b->usage & VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT) && !(props.bufferFeatures & VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT)) return -1;
        if ((b->usage & VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT) && !(props.bufferFeatures & VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT)) return -1;
        VkBufferViewCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,nullptr,0,b->buffer,VkFormat(q.x),q.offset,q.range};
        auto v=std::make_shared<BufferViewState>();
        v->owner_device=q.device;
        v->buffer=q.resource;
        auto rc=vkCreateBufferView(d->device,&ci,nullptr,&v->view);
        if (rc) return reply(out,rc);
        auto id=buffer_views.insert(v);
        if (!id) { vkDestroyBufferView(d->device,v->view,nullptr); return -1; }
        return reply(out,VK_SUCCESS,id);
    }
    if (!d->compute) return reply(out,VK_ERROR_FEATURE_NOT_PRESENT);
    if (q.op==wire::PipelineCreate) {
        auto l=pipeline_layouts.get(q.object);
        auto s=shaders.get(q.resource);
        if (!l || !s || l->owner_device!=q.device || s->owner_device!=q.device ||
            !q.x || q.x>255 || q.y>256 || q.z>32768 || r.left<q.x) return -1;
        char name[256]{};
        for (u32 i=0;i<q.x;++i) if (!r.get(name[i]) || !name[i]) return -1;
        std::vector<VkSpecializationMapEntry> entries;
        for (u32 i=0;i<q.y;++i) {
            wire::SpecEntry e{};
            if (!r.get(e) || !e.size || e.offset>=q.z || e.size>q.z-e.offset) return -1;
            for (auto prev:entries) if (prev.constantID==e.id) return -1;
            entries.push_back({e.id,e.offset,e.size});
        }
        if (r.left!=q.z) return -1;
        std::vector<u32> data((q.z+3)/4);
        if (q.z) std::memcpy(data.data(),r.p,q.z);
        VkSpecializationInfo sp{q.y,entries.data(),q.z,data.data()};
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_COMPUTE_BIT,
                  s->module,name,q.y ? &sp : nullptr};
        ci.layout=l->layout;
        auto p=std::make_shared<PipelineState>();
        p->owner_device=q.device;
        p->device=d->device;
        p->compute=true;
        auto rc=vkCreateComputePipelines(d->device,VK_NULL_HANDLE,1,&ci,nullptr,&p->pipeline);
        if (rc) return reply(out,rc);
        auto id=pipelines.insert(p);
        if (!id) { vkDestroyPipeline(d->device,p->pipeline,nullptr); return -1; }
        return reply(out,VK_SUCCESS,id);
    }
    auto c=command_buffers.get(q.object);
    if (!c || c->owner_device!=q.device || !c->recording || !c->compute_bound || c->inside()) return -1;
    if (q.op==wire::Dispatch) {
        const auto* max=d->limits.maxComputeWorkGroupCount;
        if (q.x>max[0] || q.y>max[1] || q.z>max[2]) return -1;
        vkCmdDispatch(c->cmd,q.x,q.y,q.z);
    } else if (q.op==wire::Indirect) {
        auto b=buffers.get(q.resource);
        if (!b || b->owner_device!=q.device || !(b->usage & VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT) ||
            q.offset%4 || q.offset>b->size || b->size-q.offset<12) return -1;
        vkCmdDispatchIndirect(c->cmd,b->buffer,q.offset);
    } else return -1;
    return reply(out,VK_SUCCESS);
}
