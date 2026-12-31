// Rebuild the host pointer graph only after checking ownership and attachment compatibility.
i32 rendering_command(Op op, const u8* in, u32 size, std::vector<u8>& out) {
    if (size != (op == Op::CmdBeginRendering ? sizeof(RenderingReq) : sizeof(DestroyResourceReq))) return -1;
    RenderingReq q{};
    std::memcpy(&q, in, size);
    auto dev = devices.get(q.device);
    auto cs = command_buffers.get(q.cmd);
    if (!dev || !(dev->enabled & kRendering) || !cs || !cs->recording || cs->owner_device != q.device) return -1;
    if (op == Op::CmdEndRendering) {
        if (!cs->dynamic) return -1;
        dev->fn.end_rendering(cs->cmd);
        cs->dynamic = false;
        return reply(out, VK_SUCCESS);
    }
    const auto& l = dev->limits;
    const u64 right = u64(q.width) + q.x, bottom = u64(q.height) + q.y;
    if (cs->inside() || q.x < 0 || q.y < 0 || !q.width || !q.height || !q.layers ||
        right > l.maxFramebufferWidth || bottom > l.maxFramebufferHeight || q.layers > l.maxFramebufferLayers ||
        q.count > kColors || q.count > l.maxColorAttachments) return -1;
    RenderingFormats formats{};
    formats.count = q.count;
    VkRenderingAttachmentInfo colors[kColors]{}, depth{}, stencil{};
    auto attachment = [&](const RenderingAttachment& a, VkRenderingAttachmentInfo& dst, u32 aspect, u32& format) {
        dst.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        if (!a.view) return !a.mode;
        const bool color = aspect == VK_IMAGE_ASPECT_COLOR_BIT;
        const auto usage = color ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        auto view = [&](u64 handle, u32 layout, bool resolve, VkImageView& result) {
            auto v = image_views.get(handle);
            if (!v || v->owner_device != q.device) return false;
            auto img = images.get(v->image);
            const auto& r = v->info.subresourceRange;
            if (!img || img->owner_device != q.device || !(img->usage & usage) || !(r.aspectMask & aspect) ||
                r.levelCount != 1 || r.layerCount < q.layers || r.baseMipLevel >= 32 ||
                (v->info.viewType != VK_IMAGE_VIEW_TYPE_2D && v->info.viewType != VK_IMAGE_VIEW_TYPE_2D_ARRAY) ||
                right > std::max(1u, img->width >> r.baseMipLevel) || bottom > std::max(1u, img->height >> r.baseMipLevel))
                return false;
            if (layout != VK_IMAGE_LAYOUT_GENERAL &&
                layout != (color ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) &&
                !(layout == VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL && (dev->enabled & kSync2))) return false;
            if (resolve) {
                if (img->samples != 1 || u32(v->info.format) != format) return false;
            } else {
                if (formats.samples && formats.samples != img->samples) return false;
                formats.samples = img->samples;
                format = v->info.format;
            }
            result = v->view;
            return true;
        };
        if (!view(a.view, a.layout, false, dst.imageView) || a.load > VK_ATTACHMENT_LOAD_OP_DONT_CARE ||
            (a.store > VK_ATTACHMENT_STORE_OP_DONT_CARE && a.store != VK_ATTACHMENT_STORE_OP_NONE)) return false;
        dst.imageLayout = VkImageLayout(a.layout);
        dst.loadOp = VkAttachmentLoadOp(a.load);
        dst.storeOp = VkAttachmentStoreOp(a.store);
        std::memcpy(&dst.clearValue, a.clear, sizeof(a.clear));
        if (!a.mode) return true;
        u32 modes = aspect == VK_IMAGE_ASPECT_DEPTH_BIT ? dev->resolve.supportedDepthResolveModes :
                                                         dev->resolve.supportedStencilResolveModes;
        if (color) {
            // Integer formats use sample zero. Normalized, scaled, sRGB and float formats average.
            const bool integer = (format >= 9 && format <= 57 && ((format - 9) % 7 == 4 || (format - 9) % 7 == 5)) ||
                (format >= 58 && format <= 69 && (format - 58) % 6 >= 4) ||
                (format >= 70 && format <= 97 && ((format - 70) % 7 == 4 || (format - 70) % 7 == 5)) ||
                (format >= 98 && format <= 121 && (format - 98) % 3 != 2);
            modes = integer ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_AVERAGE_BIT;
        }
        if ((a.mode & (a.mode - 1)) || !(modes & a.mode) || formats.samples == 1 ||
            !view(a.resolve, a.resolve_layout, true, dst.resolveImageView)) return false;
        dst.resolveMode = VkResolveModeFlagBits(a.mode);
        dst.resolveImageLayout = VkImageLayout(a.resolve_layout);
        return true;
    };
    for (u32 i = 0; i < q.count; ++i)
        if (!attachment(q.colors[i], colors[i], VK_IMAGE_ASPECT_COLOR_BIT, formats.colors[i])) return -1;
    if (q.depth && !attachment(q.ds[0], depth, VK_IMAGE_ASPECT_DEPTH_BIT, formats.depth)) return -1;
    if (q.stencil && !attachment(q.ds[1], stencil, VK_IMAGE_ASPECT_STENCIL_BIT, formats.stencil)) return -1;
    if (depth.imageView && stencil.imageView) {
        if (depth.imageView != stencil.imageView ||
            (depth.resolveMode && stencil.resolveMode && depth.resolveImageView != stencil.resolveImageView)) return -1;
        if (depth.resolveMode != stencil.resolveMode &&
            !(depth.resolveMode && stencil.resolveMode ? dev->resolve.independentResolve : dev->resolve.independentResolveNone))
            return -1;
    }
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO, nullptr, 0, {{q.x, q.y}, {q.width, q.height}},
                         q.layers, 0, q.count, colors, q.depth ? &depth : nullptr, q.stencil ? &stencil : nullptr};
    dev->fn.begin_rendering(cs->cmd, &info);
    cs->dynamic = true;
    cs->area=info.renderArea;
    cs->layers=q.layers;
    cs->rendering = formats;
    return reply(out, VK_SUCCESS);
}

bool pipeline_attachments(const LogicalDeviceState& dev, const CreateGraphicsPipelineReq& q,
                          VkFormat* colors, VkPipelineColorBlendAttachmentState* blend,
                          VkPipelineDepthStencilStateCreateInfo& ds) {
    const auto& f = q.formats;
    auto supports = [&](u32 fmt, VkFormatFeatureFlags mask) {
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(dev.gpu, VkFormat(fmt), &props);
        return (props.optimalTilingFeatures & mask) == mask;
    };
    for (u32 i = 0; i < f.count; ++i) {
        const auto& b = q.blend[i];
        if ((b.mask & ~15u) || (i && std::memcmp(&b, q.blend, sizeof(b)))) return false;
        blend[i].colorWriteMask = b.mask;
        if (b.enabled) {
            if (b.src > 14 || b.dst > 14 || b.src_alpha > 14 || b.dst_alpha > 14 || b.op > 4 || b.alpha_op > 4)
                return false;
            blend[i] = {VK_TRUE, VkBlendFactor(b.src), VkBlendFactor(b.dst), VkBlendOp(b.op),
                        VkBlendFactor(b.src_alpha), VkBlendFactor(b.dst_alpha), VkBlendOp(b.alpha_op), b.mask};
        }
        if (q.render_pass) continue;
        const u32 fmt = f.colors[i];
        if (fmt && (fmt > VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 || !(dev.limits.framebufferColorSampleCounts & f.samples) ||
            !supports(fmt, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                (b.enabled ? VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT : 0)))) return false;
        colors[i] = VkFormat(fmt);
    }
    if (f.depth && (f.depth < VK_FORMAT_D16_UNORM || f.depth > VK_FORMAT_D32_SFLOAT_S8_UINT ||
        f.depth == VK_FORMAT_S8_UINT || !(dev.limits.framebufferDepthSampleCounts & f.samples) ||
        !supports(f.depth, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))) return false;
    if (f.stencil && (f.stencil < VK_FORMAT_S8_UINT || f.stencil > VK_FORMAT_D32_SFLOAT_S8_UINT ||
        !(dev.limits.framebufferStencilSampleCounts & f.samples) || (f.depth && f.depth != f.stencil) ||
        !supports(f.stencil, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))) return false;
    const auto& d = q.depth;
    if (d.test && d.compare > VK_COMPARE_OP_ALWAYS) return false;
    ds.depthTestEnable = !!d.test;
    ds.depthWriteEnable = !!d.write;
    ds.depthCompareOp = d.test ? VkCompareOp(d.compare) : VK_COMPARE_OP_ALWAYS;
    ds.stencilTestEnable = !!d.stencil;
    auto face = [](StencilFace s, VkStencilOpState& dst) {
        if (s.fail > 7 || s.pass > 7 || s.depth_fail > 7 || s.compare > 7) return false;
        dst = {VkStencilOp(s.fail), VkStencilOp(s.pass), VkStencilOp(s.depth_fail), VkCompareOp(s.compare),
               s.compare_mask, s.write_mask, s.reference};
        return true;
    };
    return !d.stencil || (face(d.front, ds.front) && face(d.back, ds.back));
}
