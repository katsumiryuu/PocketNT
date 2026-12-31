struct DescriptorCopyAbi {
    u32 type; const void* next; u64 src; u32 sb, si; u64 dst; u32 db, di, count;
};
struct TemplateAbi {
    u32 type; const void* next; u32 flags, count; const TemplateEntry* entries;
    u32 kind; u64 layout; u32 point; u64 pipeline_layout; u32 set;
};
static_assert(sizeof(DescriptorCopyAbi)==(sizeof(void*)==8 ? 56 : 48));
static_assert(sizeof(TemplateAbi)==(sizeof(void*)==8 ? 72 : 56));
static_assert(sizeof(VkDescriptorImageInfoAbi)==24 && sizeof(VkDescriptorBufferInfoAbi)==24);

VkResult VKAPI_CALL pnt_vkAllocateDescriptorSets(void* d,const VkDescriptorSetAllocateInfoAbi* ai,u64* sets) {
    if (!d || !ai || ai->pNext || !ai->descriptorPool || !ai->descriptorSetCount || ai->descriptorSetCount>4096 ||
        !sets || !ai->pSetLayouts) return VK_ERROR_INITIALIZATION_FAILED;
    const u32 n=ai->descriptorSetCount;
    wire::Writer w;
    w.put(wire::DescriptorBatch{handle_of(d),ai->descriptorPool,n,0});
    for (u32 i=0;i<n;++i) { w.put(ai->pSetLayouts[i]); sets[i]=0; }
    std::vector<u64> result(n+1);
    auto* client=get_client();
    u32 size=0;
    if (!client || !client->query(pntvk::Op::DescriptorBatch,w.bytes.data(),u32(w.bytes.size()),result.data(),
                                  (n+1)*8,&size) || size<8) return VK_ERROR_INITIALIZATION_FAILED;
    if (result[0]) return VkResult(result[0]);
    if (size!=(n+1)*8) return VK_ERROR_INITIALIZATION_FAILED;
    std::memcpy(sets,result.data()+1,n*8);
    return VK_SUCCESS;
}
VkResult VKAPI_CALL pnt_vkFreeDescriptorSets(void* d,u64 pool,u32 n,const u64* sets) {
    if (!d || !pool || !n || n>4096 || !sets) return VK_ERROR_INITIALIZATION_FAILED;
    wire::Writer w;
    w.put(wire::DescriptorBatch{handle_of(d),pool,n,1});
    for (u32 i=0;i<n;++i) w.put(sets[i]);
    return rpc(pntvk::Op::DescriptorBatch,w);
}

void write_element(void* d,u64 set,u32 binding,u32 index,u32 type,const void* ptr) {
    auto* client=get_client();
    if (!client || !ptr || type>10) return;
    pntvk::UpdateDescriptorSetReq q{};
    q.device=handle_of(d);
    q.dst_set=set;
    q.dst_binding=binding;
    q.dst_array_element=index;
    q.descriptor_type=type;
    if (type==4 || type==5) {
        std::memcpy(&q.buffer,ptr,sizeof(u64));
    } else if (type>=6 && type<=9) {
        VkDescriptorBufferInfoAbi b{};
        std::memcpy(&b,ptr,sizeof(b));
        q.buffer=b.buffer; q.offset=b.offset; q.range=b.range;
    } else {
        VkDescriptorImageInfoAbi im{};
        std::memcpy(&im,ptr,sizeof(im));
        if (type<=1) q.sampler=im.sampler;
        if (type) { q.image_view=im.imageView; q.image_layout=im.imageLayout; }
    }
    (void)client->update_descriptor_set(q);
}
void VKAPI_CALL pnt_vkUpdateDescriptorSets(void* d,u32 n,const VkWriteDescriptorSetAbi* writes,
                                           u32 copies,const DescriptorCopyAbi* copy) {
    if (!d || (n && !writes) || (copies && !copy)) return;
    for (u32 i=0;i<n;++i) {
        const auto& w=writes[i];
        if (w.sType!=35 || w.pNext || w.descriptorType>10 || w.descriptorCount>65536 ||
            w.dstArrayElement>~0u-w.descriptorCount) return;
        for (u32 j=0;j<w.descriptorCount;++j) {
            const void* data=nullptr;
            if (w.descriptorType==4 || w.descriptorType==5) {
                if (w.pTexelBufferView) data=w.pTexelBufferView+j;
            } else if (w.descriptorType>=6 && w.descriptorType<=9) {
                if (w.pBufferInfo) data=w.pBufferInfo+j;
            } else if (w.pImageInfo) data=w.pImageInfo+j;
            write_element(d,w.dstSet,w.dstBinding,w.dstArrayElement+j,w.descriptorType,data);
        }
    }
    for (u32 i=0;i<copies;++i) {
        auto& c=copy[i];
        if (c.type!=36 || c.next || !c.count) return;
        wire::DescriptorCopy q{handle_of(d),c.src,c.dst,c.sb,c.si,c.db,c.di,c.count,0};
        if (single_rpc(pntvk::Op::DescriptorCopy,q)) return;
    }
}

// Offsets refer to guest memory. Expand templates in the ICD, never send pData or size_t.
std::mutex template_mu;
u64 next_template=1;
VkResult VKAPI_CALL pnt_vkCreateDescriptorUpdateTemplate(void* d,const TemplateAbi* ci,const void*,u64* out) {
    if (!d || !out || !ci || ci->type!=1000085000 || ci->next || ci->kind || ci->flags ||
        !ci->layout || !ci->count || ci->count>256 || !ci->entries) return VK_ERROR_FEATURE_NOT_PRESENT;
    wire::Writer w;
    w.put(wire::TemplateCheck{handle_of(d),ci->layout,0,ci->count,0});
    for (u32 i=0;i<ci->count;++i) {
        const auto& e=ci->entries[i];
        const size_t bytes=e.type==4 || e.type==5 ? 8 : 24;
        if (e.type>10 || !e.count || e.count>65536 || e.element>~0u-e.count || e.offset>SIZE_MAX-bytes ||
            (e.count>1 && e.stride>(SIZE_MAX-e.offset-bytes)/(e.count-1))) return VK_ERROR_INITIALIZATION_FAILED;
        w.put(wire::TemplateBinding{e.binding,e.element,e.count,e.type});
    }
    if (rpc(pntvk::Op::TemplateCheck,w)) return VK_ERROR_INITIALIZATION_FAILED;
    std::lock_guard lock(template_mu);
    *out=next_template++;
    auto& t=static_cast<DispatchableObject*>(d)->templates[*out];
    t.layout=ci->layout;
    t.entries.assign(ci->entries,ci->entries+ci->count);
    return VK_SUCCESS;
}
void VKAPI_CALL pnt_vkDestroyDescriptorUpdateTemplate(void* d,u64 id,const void*) {
    std::lock_guard lock(template_mu);
    if (d) static_cast<DispatchableObject*>(d)->templates.erase(id);
}
void VKAPI_CALL pnt_vkUpdateDescriptorSetWithTemplate(void* d,u64 set,u64 id,const void* data) {
    if (!d || !data || !set) return;
    GuestTemplate t;
    {
        std::lock_guard lock(template_mu);
        auto& table=static_cast<DispatchableObject*>(d)->templates;
        auto it=table.find(id);
        if (it==table.end()) return;
        t=it->second;
    }
    if (single_rpc(pntvk::Op::TemplateCheck,wire::TemplateCheck{handle_of(d),t.layout,set,0,0})) return;
    for (const auto& e:t.entries) for (u32 j=0;j<e.count;++j)
        write_element(d,set,e.binding,e.element+j,e.type,static_cast<const unsigned char*>(data)+e.offset+j*e.stride);
}
