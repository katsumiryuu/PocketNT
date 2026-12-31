# PocketNT 1C.5 rendering checkpoint

Protocol v7 changes pipeline and layout messages. Install the kernel, daemon and ICDs together.
Keep the signed 7f19dd3 build and its v6 test kit separate.

The exposed API stays at Vulkan 1.0. Direct ICD tests query and enable
VkPhysicalDeviceDynamicRenderingFeatures using the same pNext negotiation as vk_modern.
The host needs Vulkan 1.3 with dynamicRendering, or Vulkan 1.2 with the KHR extension and feature.
Both entry points must resolve at device creation. The guest does not enumerate or accept
VK_KHR_dynamic_rendering as an extension name. Its Vulkan 1.0 extension dependencies include
VK_KHR_depth_stencil_resolve and VK_KHR_create_renderpass2, which the guest lacks.
Direct ICD results do not imply loader or DXVK compatibility.

The bridge handles primary inline rendering, one viewport/scissor, up to eight color targets
with identical blend state, 16 vertex bindings and attributes, and 128 bytes of push constants.
Use explicit image transitions. Multiview, suspension, resumption, secondary command buffers,
independent blend and additional pNext structures are outside this subset.
Legacy render passes retain the single color attachment path.

Run scripts/test_vk_bridge.sh with VK_DRIVER_FILES pointing to the Lavapipe ICD and
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation. vk_rendering compares all pixels in
one single-sample image and two 4x MSAA resolves, and checks rejects before submission.
On a real device run RUN-ALL.cmd in the extracted kit. Check each log after its commit header
against the corresponding tests/guest expected file. Some older tests report errors in
stdout even on exit code zero. Preserve all logs before running the kit again.
