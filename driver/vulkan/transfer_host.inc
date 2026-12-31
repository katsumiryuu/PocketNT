template<class T> bool regions(wire::Reader r,std::vector<T>& dst) {
    if (!r.left || r.left%sizeof(T)) return false;
    dst.resize(r.left/sizeof(T));
    for (auto& v:dst) if (!r.get(v)) return false;
    return true;
}
i32 transfer_command(wire::Reader r,std::vector<u8>& out) {
    static_assert(sizeof(VkImageCopy)==68 && sizeof(VkImageResolve)==68 && sizeof(VkImageBlit)==80 &&
                  sizeof(VkImageSubresourceRange)==20);
    wire::Transfer q{};
    if (!r.get(q)) return -1;
    auto c=command_buffers.get(q.cmd);
    if (!c || !c->recording || c->owner_device!=q.device) return -1;
    if (q.op==wire::ClearAttachments) {
        static_assert(sizeof(VkClearAttachment)==24 && sizeof(VkClearRect)==24);
        if (!c->inside() || !q.offset || !q.size || q.offset>r.left/24 || q.size>r.left/24 ||
            (q.offset+q.size)*24!=r.left) return -1;
        std::vector<VkClearAttachment> targets(q.offset);
        std::vector<VkClearRect> rects(q.size);
        for (auto& a:targets) {
            if (!r.get(a)) return -1;
            if (a.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT) {
                if (c->dynamic ? (a.colorAttachment>=c->rendering.count || !c->rendering.colors[a.colorAttachment])
                               : a.colorAttachment!=0) return -1;
            } else if (!c->dynamic || !a.aspectMask || (a.aspectMask & ~6u) ||
                       ((a.aspectMask & 2) && !c->rendering.depth) || ((a.aspectMask & 4) && !c->rendering.stencil)) return -1;
        }
        for (auto& v:rects) {
            if (!r.get(v) || !v.layerCount || v.baseArrayLayer>=c->layers || v.layerCount>c->layers-v.baseArrayLayer ||
                v.rect.offset.x<c->area.offset.x || v.rect.offset.y<c->area.offset.y ||
                !v.rect.extent.width || !v.rect.extent.height ||
                u64(v.rect.offset.x)+v.rect.extent.width>u64(c->area.offset.x)+c->area.extent.width ||
                u64(v.rect.offset.y)+v.rect.extent.height>u64(c->area.offset.y)+c->area.extent.height) return -1;
        }
        vkCmdClearAttachments(c->cmd,u32(q.offset),targets.data(),u32(q.size),rects.data());
        return reply(out,VK_SUCCESS);
    }
    if (c->inside()) return -1;
    if (q.op==wire::Fill || q.op==wire::Update) {
        auto b=buffers.get(q.dst);
        if (!b || b->owner_device!=q.device || !(b->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) ||
            !q.size || q.offset%4 || q.offset>=b->size ||
            (q.size!=VK_WHOLE_SIZE && (q.size%4 || q.size>b->size-q.offset))) return -1;
        if (q.op==wire::Fill) {
            if (r.left) return -1;
            vkCmdFillBuffer(c->cmd,b->buffer,q.offset,q.size,q.value[0]);
        } else {
            if (q.size!=r.left || q.size>65536) return -1;
            std::vector<u32> data(r.left/4);
            std::memcpy(data.data(),r.p,r.left);
            vkCmdUpdateBuffer(c->cmd,b->buffer,q.offset,q.size,data.data());
        }
        return reply(out,VK_SUCCESS);
    }
    auto b=images.get(q.dst);
    auto dl=VkImageLayout(q.dst_layout),sl=VkImageLayout(q.src_layout);
    if (!b || b->owner_device!=q.device || !(b->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        (dl!=VK_IMAGE_LAYOUT_GENERAL && dl!=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)) return -1;
    auto span=[](u32 base,u32 n,u32 limit) {
        return base<limit && n && (n==~0u || n<=limit-base);
    };
    if (q.op==wire::Color || q.op==wire::Depth) {
        std::vector<VkImageSubresourceRange> v;
        if (!regions(r,v)) return -1;
        for (auto& sub:v) {
            if (!span(sub.baseMipLevel,sub.levelCount,b->levels) || !span(sub.baseArrayLayer,sub.layerCount,b->layers) ||
                !sub.aspectMask || (sub.aspectMask & ~(q.op==wire::Color ? 1u : 6u))) return -1;
        }
        VkClearValue val{};
        std::memcpy(&val,q.value,sizeof(val));
        if (q.op==wire::Color) vkCmdClearColorImage(c->cmd,b->image,dl,&val.color,v.size(),v.data());
        else vkCmdClearDepthStencilImage(c->cmd,b->image,dl,&val.depthStencil,v.size(),v.data());
        return reply(out,VK_SUCCESS);
    }
    auto a=images.get(q.src);
    if (!a || a->owner_device!=q.device || !(a->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        (sl!=VK_IMAGE_LAYOUT_GENERAL && sl!=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)) return -1;
    auto valid=[&](auto& v) {
        if (!regions(r,v)) return false;
        for (auto& region:v) {
            auto s=region.srcSubresource,d=region.dstSubresource;
            if (s.mipLevel>=a->levels || d.mipLevel>=b->levels || s.aspectMask!=d.aspectMask ||
                s.layerCount!=d.layerCount || s.layerCount==~0u ||
                !span(s.baseArrayLayer,s.layerCount,a->layers) || !span(d.baseArrayLayer,d.layerCount,b->layers)) return false;
        }
        return true;
    };
    if (q.op==wire::Blit) {
        std::vector<VkImageBlit> v;
        if (a->samples!=1 || b->samples!=1 || q.filter>1 || !valid(v)) return -1;
        vkCmdBlitImage(c->cmd,a->image,sl,b->image,dl,v.size(),v.data(),VkFilter(q.filter));
    } else if (q.op==wire::Resolve) {
        std::vector<VkImageResolve> v;
        if (a->samples==1 || b->samples!=1 || !valid(v)) return -1;
        vkCmdResolveImage(c->cmd,a->image,sl,b->image,dl,v.size(),v.data());
    } else if (q.op==wire::ImageCopy) {
        std::vector<VkImageCopy> v;
        if (a->samples!=b->samples || !valid(v)) return -1;
        vkCmdCopyImage(c->cmd,a->image,sl,b->image,dl,v.size(),v.data());
    } else return -1;
    return reply(out,VK_SUCCESS);
}
