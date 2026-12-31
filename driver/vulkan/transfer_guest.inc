// Only pointer-free, fixed-width region bodies cross the wire. Strip every *2 header.
struct ImageCopyAbi {
    VkImageSubresourceLayersAbi src; VkOffset3DAbi from;
    VkImageSubresourceLayersAbi dst; VkOffset3DAbi to;
    VkExtent3DAbi extent;
};
struct BlitAbi {
    VkImageSubresourceLayersAbi src; VkOffset3DAbi from[2];
    VkImageSubresourceLayersAbi dst; VkOffset3DAbi to[2];
};
static_assert(sizeof(ImageCopyAbi)==68 && sizeof(BlitAbi)==80 && sizeof(VkImageSubresourceRangeAbi)==20);
static_assert(sizeof(VkBufferCopyAbi)==24 && sizeof(VkBufferImageCopyAbi)==56);

void transfer(void* cmd,wire::Transfer q,u32 count,const void* data,u32 stride) {
    auto* c=static_cast<DispatchableObject*>(cmd);
    if (!c) return;
    q.device=c->owner_device;
    q.cmd=c->remote_handle;
    wire::Writer w;
    w.put(q);
    if ((stride && (!data || !count || count>(pntvk::kMaxQueryBytes-sizeof(q))/stride))) {
        c->recording_error=true;
        return;
    }
    if (stride) {
        auto* b=static_cast<const unsigned char*>(data);
        w.bytes.insert(w.bytes.end(),b,b+count*stride);
    }
    if (rpc(pntvk::Op::Transfer,w)) c->recording_error=true;
}
void VKAPI_CALL pnt_vkCmdCopyImage(void* c,u64 a,u32 al,u64 b,u32 bl,u32 n,const ImageCopyAbi* r) {
    transfer(c,{0,0,a,b,0,0,wire::ImageCopy,al,bl},n,r,sizeof(*r));
}
void VKAPI_CALL pnt_vkCmdResolveImage(void* c,u64 a,u32 al,u64 b,u32 bl,u32 n,const ImageCopyAbi* r) {
    transfer(c,{0,0,a,b,0,0,wire::Resolve,al,bl},n,r,sizeof(*r));
}
void VKAPI_CALL pnt_vkCmdBlitImage(void* c,u64 a,u32 al,u64 b,u32 bl,u32 n,const BlitAbi* r,u32 filter) {
    transfer(c,{0,0,a,b,0,0,wire::Blit,al,bl,filter},n,r,sizeof(*r));
}
void clear_image(void* c,u64 b,u32 layout,const void* value,u32 count,const VkImageSubresourceRangeAbi* ranges,u32 op) {
    wire::Transfer q{0,0,0,b,0,0,op,0,layout};
    if (value) std::memcpy(q.value,value,op==wire::Color ? 16 : 8);
    transfer(c,q,value ? count : 0,ranges,sizeof(*ranges));
}
void VKAPI_CALL pnt_vkCmdClearColorImage(void* c,u64 b,u32 l,const void* v,u32 n,const VkImageSubresourceRangeAbi* r) {
    clear_image(c,b,l,v,n,r,wire::Color);
}
void VKAPI_CALL pnt_vkCmdClearDepthStencilImage(void* c,u64 b,u32 l,const void* v,u32 n,const VkImageSubresourceRangeAbi* r) {
    clear_image(c,b,l,v,n,r,wire::Depth);
}
void VKAPI_CALL pnt_vkCmdFillBuffer(void* c,u64 b,u64 offset,u64 size,u32 value) {
    transfer(c,{0,0,0,b,offset,size,wire::Fill,0,0,0,{value}},0,nullptr,0);
}
void VKAPI_CALL pnt_vkCmdUpdateBuffer(void* c,u64 b,u64 offset,u64 size,const void* data) {
    if (!data || !size || size>65536 || size%4 || offset>~u64(0)-size) {
        if (c) static_cast<DispatchableObject*>(c)->recording_error=true;
        return;
    }
    // A legal 64 KiB update plus its wire header exceeds one control message.
    for (u64 pos=0;pos<size;) {
        u32 n=u32(std::min<u64>(size-pos,pntvk::kMaxQueryBytes-sizeof(wire::Transfer)));
        transfer(c,{0,0,0,b,offset+pos,n,wire::Update},n,static_cast<const unsigned char*>(data)+pos,1);
        pos+=n;
    }
}

template<class T> struct Region2 { u32 type; const void* next; T body; };
struct BufferCopy2 { u32 type; const void* next; u64 src,dst; u32 count; const Region2<VkBufferCopyAbi>* regions; };
struct Upload2 { u32 type; const void* next; u64 src,dst; u32 dl,count; const Region2<VkBufferImageCopyAbi>* regions; };
struct Read2 { u32 type; const void* next; u64 src; u32 sl; u64 dst; u32 count; const Region2<VkBufferImageCopyAbi>* regions; };
template<class T> struct Image2 { u32 type; const void* next; u64 src; u32 sl; u64 dst; u32 dl,count; const Region2<T>* regions; };
struct Blit2 { u32 type; const void* next; u64 src; u32 sl; u64 dst; u32 dl,count; const Region2<BlitAbi>* regions; u32 filter; };
static_assert(sizeof(Region2<ImageCopyAbi>)==(sizeof(void*)==8 ? 88 : 76));
static_assert(sizeof(Image2<ImageCopyAbi>)==(sizeof(void*)==8 ? 56 : 48));
static_assert(sizeof(Blit2)==(sizeof(void*)==8 ? 64 : 48));
template<class T,class I> bool unpack2(void* cmd,const I* ci,u32 type,u32 region,std::vector<T>& v) {
    auto* c=static_cast<DispatchableObject*>(cmd);
    if (!c || c->recording_error) return false;
    c->recording_error=true;
    if (!ci || ci->type!=1000337000u+type || ci->next || !ci->count || ci->count>65536/sizeof(T) || !ci->regions)
        return false;
    for (u32 i=0;i<ci->count;++i) {
        const auto& r=ci->regions[i];
        if (r.type!=1000337000u+region || r.next) return false;
        v.push_back(r.body);
    }
    c->recording_error=false;
    return true;
}
void VKAPI_CALL pnt_vkCmdCopyBuffer2(void* c,const BufferCopy2* i) {
    std::vector<VkBufferCopyAbi> v;
    if (unpack2(c,i,0,6,v)) pnt_vkCmdCopyBuffer(c,i->src,i->dst,i->count,v.data());
}
void VKAPI_CALL pnt_vkCmdCopyBufferToImage2(void* c,const Upload2* i) {
    std::vector<VkBufferImageCopyAbi> v;
    if (unpack2(c,i,2,9,v)) pnt_vkCmdCopyBufferToImage(c,i->src,i->dst,i->dl,i->count,v.data());
}
void VKAPI_CALL pnt_vkCmdCopyImageToBuffer2(void* c,const Read2* i) {
    std::vector<VkBufferImageCopyAbi> v;
    if (unpack2(c,i,3,9,v)) pnt_vkCmdCopyImageToBuffer(c,i->src,i->sl,i->dst,i->count,v.data());
}
void VKAPI_CALL pnt_vkCmdCopyImage2(void* c,const Image2<ImageCopyAbi>* i) {
    std::vector<ImageCopyAbi> v;
    if (unpack2(c,i,1,7,v)) pnt_vkCmdCopyImage(c,i->src,i->sl,i->dst,i->dl,i->count,v.data());
}
void VKAPI_CALL pnt_vkCmdResolveImage2(void* c,const Image2<ImageCopyAbi>* i) {
    std::vector<ImageCopyAbi> v;
    if (unpack2(c,i,5,10,v)) pnt_vkCmdResolveImage(c,i->src,i->sl,i->dst,i->dl,i->count,v.data());
}
void VKAPI_CALL pnt_vkCmdBlitImage2(void* c,const Blit2* i) {
    std::vector<BlitAbi> v;
    if (unpack2(c,i,4,8,v)) pnt_vkCmdBlitImage(c,i->src,i->sl,i->dst,i->dl,i->count,v.data(),i->filter);
}

struct ClearTargetAbi { u32 aspects, index, clear[4]; };
struct ClearRectAbi { VkRect2DAbi rect; u32 base, layers; };
static_assert(sizeof(ClearTargetAbi)==24 && sizeof(ClearRectAbi)==24);
void VKAPI_CALL pnt_vkCmdClearAttachments(void* cmd,u32 n,const ClearTargetAbi* targets,u32 count,const ClearRectAbi* rects) {
    auto* c=static_cast<DispatchableObject*>(cmd);
    if (!c) return;
    if (!targets || !rects || !n || !count || u64(n)+count>(pntvk::kMaxQueryBytes-sizeof(wire::Transfer))/24) {
        c->recording_error=true;
        return;
    }
    wire::Writer w;
    w.put(wire::Transfer{c->owner_device,c->remote_handle,0,0,n,count,wire::ClearAttachments});
    for (u32 i=0;i<n;++i) w.put(targets[i]);
    for (u32 i=0;i<count;++i) w.put(rects[i]);
    if (rpc(pntvk::Op::Transfer,w)) c->recording_error=true;
}
