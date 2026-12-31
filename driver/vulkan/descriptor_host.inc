// Validate an entire allocation/free before changing the pool or publishing handles.
i32 descriptor_batch(wire::Reader r,std::vector<u8>& out) {
    wire::DescriptorBatch q{};
    if (!r.get(q) || !q.count || q.count>4096 || r.left!=8*q.count) return -1;
    auto pool=descriptor_pools.get(q.pool);
    if (!pool || pool->owner_device!=q.device || (q.release && !(pool->flags & 1))) return -1;
    std::vector<std::shared_ptr<DescriptorSetLayoutState>> layouts;
    std::vector<VkDescriptorSetLayout> native;
    std::vector<VkDescriptorSet> sets(q.count);
    std::vector<u64> ids(q.count+1);
    u64 needed[11]{};
    for (u32 i=0;i<q.count;++i) {
        u64 id{};
        if (!r.get(id)) return -1;
        std::shared_ptr<DescriptorSetLayoutState> layout;
        if (q.release) {
            if (!id) continue;
            auto ds=descriptor_sets.get(id);
            if (!ds || ds->owner_device!=q.device || ds->owner_pool!=q.pool ||
                std::find(ids.begin(),ids.end(),id)!=ids.end()) return -1;
            ids[i+1]=id;
            sets[i]=ds->set;
            layout=ds->layout;
        } else {
            layout=descriptor_set_layouts.get(id);
            if (!layout || layout->owner_device!=q.device) return -1;
            native.push_back(layout->layout);
        }
        layouts.push_back(layout);
        for (u32 k=0;k<layout->info.binding_count;++k) {
            auto b=layout->info.bindings[k];
            needed[b.descriptor_type]+=b.descriptor_count;
        }
    }
    if (q.release) {
        auto rc=vkFreeDescriptorSets(pool->device,pool->pool,q.count,sets.data());
        if (rc) return reply(out,rc);
        for (auto id:ids) if (id) descriptor_sets.erase(id);
        pool->used-=u32(layouts.size());
        for (u32 i=0;i<11;++i) pool->remaining[i]+=needed[i];
        return reply(out,VK_SUCCESS);
    }
    auto fail=[&](VkResult rc) {
        u64 result=u32(rc);
        out.resize(8);
        std::memcpy(out.data(),&result,8);
        return 0;
    };
    if (q.count>pool->capacity-pool->used) return fail(VK_ERROR_OUT_OF_POOL_MEMORY);
    for (u32 i=0;i<11;++i) if (needed[i]>pool->remaining[i]) return fail(VK_ERROR_OUT_OF_POOL_MEMORY);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool->pool,q.count,native.data()};
    // Reserve bridge handles first, including for pools without FREE_DESCRIPTOR_SET.
    for (u32 i=0;i<q.count;++i) {
        auto ds=std::make_shared<DescriptorSetState>();
        ds->owner_pool=q.pool;
        ds->owner_device=q.device;
        ds->pool=pool->pool;
        ds->device=pool->device;
        ds->layout=layouts[i];
        ids[i+1]=descriptor_sets.insert(ds);
        if (!ids[i+1]) {
            for (auto id:ids) if (id) descriptor_sets.erase(id);
            return fail(VK_ERROR_OUT_OF_HOST_MEMORY);
        }
    }
    auto rc=vkAllocateDescriptorSets(pool->device,&ai,sets.data());
    if (rc) {
        for (auto id:ids) if (id) descriptor_sets.erase(id);
        return fail(rc);
    }
    for (u32 i=0;i<q.count;++i) descriptor_sets.get(ids[i+1])->set=sets[i];
    pool->used+=q.count;
    for (u32 i=0;i<11;++i) pool->remaining[i]-=needed[i];
    out.resize(ids.size()*8);
    std::memcpy(out.data(),ids.data(),out.size());
    return 0;
}

int binding_index(const DescriptorSetState& ds,u32 number,u32 start,u32 count) {
    const auto& info=ds.layout->info;
    for (u32 i=0;i<info.binding_count;++i) {
        auto b=info.bindings[i];
        if (b.binding==number && start<b.descriptor_count && count && count<=b.descriptor_count-start) return int(i);
    }
    return -1;
}
i32 descriptor_copy(wire::Reader r,std::vector<u8>& out) {
    wire::DescriptorCopy q{};
    if (!r.get(q) || r.left) return -1;
    auto src=descriptor_sets.get(q.src),dst=descriptor_sets.get(q.dst);
    if (!src || !dst || src->owner_device!=q.device || dst->owner_device!=q.device) return -1;
    int a=binding_index(*src,q.sb,q.si,q.count),b=binding_index(*dst,q.db,q.di,q.count);
    if (a<0 || b<0 || src->layout->info.bindings[a].descriptor_type!=dst->layout->info.bindings[b].descriptor_type ||
        (src==dst && q.sb==q.db && q.si<q.di+q.count && q.di<q.si+q.count)) return -1;
    VkCopyDescriptorSet copy{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,nullptr,src->set,q.sb,q.si,dst->set,q.db,q.di,q.count};
    vkUpdateDescriptorSets(src->device,0,nullptr,1,&copy);
    return reply(out,VK_SUCCESS);
}
i32 descriptor_write(wire::Reader r) {
    UpdateDescriptorSetReq q{};
    if (!r.get(q) || r.left) return -1;
    auto ds=descriptor_sets.get(q.dst_set);
    auto dev=devices.get(q.device);
    if (!dev || !ds || ds->owner_device!=q.device) return -1;
    int idx=binding_index(*ds,q.dst_binding,q.dst_array_element,1);
    u32 type=q.descriptor_type;
    if (idx<0 || ds->layout->info.bindings[idx].descriptor_type!=type) return -1;
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,ds->set,q.dst_binding,
                            q.dst_array_element,1,VkDescriptorType(type)};
    VkDescriptorBufferInfo buffer{};
    VkDescriptorImageInfo image{};
    VkBufferView view{};
    if (type==4 || type==5) {
        auto v=buffer_views.get(q.buffer);
        if (!v || v->owner_device!=q.device) return -1;
        auto b=buffers.get(v->buffer);
        if (!b || !(b->usage & (type==4 ? 4u : 8u))) return -1;
        view=v->view;
        w.pTexelBufferView=&view;
    } else if (type>=6 && type<=9) {
        auto b=buffers.get(q.buffer);
        bool uniform=type==6 || type==8;
        auto& l=dev->limits;
        if (!b || b->owner_device!=q.device || !(b->usage & (uniform ? 16u : 32u)) ||
            q.offset>=b->size || !q.range || q.offset%(uniform ? l.minUniformBufferOffsetAlignment : l.minStorageBufferOffsetAlignment))
            return -1;
        u64 bytes=q.range==VK_WHOLE_SIZE ? b->size-q.offset : q.range;
        if (bytes>b->size-q.offset || bytes>(uniform ? l.maxUniformBufferRange : l.maxStorageBufferRange)) return -1;
        buffer={b->buffer,q.offset,q.range};
        w.pBufferInfo=&buffer;
    } else {
        if (type<=1 && !ds->layout->info.immutable[idx]) {
            auto s=samplers.get(q.sampler);
            if (!s || s->owner_device!=q.device) return -1;
            image.sampler=s->sampler;
        } else if (!type) return -1;
        if (type) {
            auto v=image_views.get(q.image_view);
            if (!v || v->owner_device!=q.device) return -1;
            auto im=images.get(v->image);
            if (!im || !(im->usage & (type==3 ? 8u : type==10 ? 128u : 4u))) return -1;
            image.imageView=v->view;
            image.imageLayout=VkImageLayout(q.image_layout);
        }
        w.pImageInfo=&image;
    }
    vkUpdateDescriptorSets(ds->device,1,&w,0,nullptr);
    return 0;
}

i32 template_check(wire::Reader r,std::vector<u8>& out) {
    wire::TemplateCheck q{};
    if (!r.get(q) || q.count>256 || r.left!=q.count*sizeof(wire::TemplateBinding)) return -1;
    if (q.set) {
        auto ds=descriptor_sets.get(q.set);
        if (q.count || !ds || ds->owner_device!=q.device || ds->layout->layout_id!=q.layout) return -1;
    } else {
        DescriptorSetState temp{};
        temp.layout=descriptor_set_layouts.get(q.layout);
        if (!temp.layout || temp.layout->owner_device!=q.device || !q.count) return -1;
        for (u32 i=0;i<q.count;++i) {
            wire::TemplateBinding b{};
            if (!r.get(b)) return -1;
            int idx=binding_index(temp,b.binding,b.element,b.count);
            if (idx<0 || temp.layout->info.bindings[idx].descriptor_type!=b.type) return -1;
        }
    }
    return reply(out,VK_SUCCESS);
}
