# Phase 1C.6 resource bridge (protocol v8)

Use a matched kernel, daemon and ICD. The guest stays at Vulkan 1.0.
Compute is exposed only on selectable graphics queues that also have the host
compute bit. Workgroup limits come from VkPhysicalDeviceLimits. Dedicated
compute queues and multiple queues are outside the current single-queue model.

## Implementation and references

* The FIFO escape lock adapts [asidko's PR 825](https://github.com/everettjf/PocketNT/pull/825)
  at 1eaef5c8476fcdb7fad00ee25547b8c2df7d7db7 under the project's GPLv3 license.
  The kernel and the native socket harness now use the same ticket lock.
* Compared [Azer-Tea's PR 849](https://github.com/everettjf/PocketNT/pull/849)
  at 4f6080cffd552bbf6c971048a61ae16feaeff0b9. This implementation packs
  the compute entry name, specialization IDs, offsets, sizes and data into a
  checked request. No shared mapping or present path was imported.
* [Vortek guest](https://github.com/brunodev85/vortek/blob/4e0d790ef8afee4766b40e194bc82d2505d5ea0f/src/vulkan_calls.c)
  tracks template metadata and enqueues copy commands. The [Winlator Android handler](https://github.com/brunodev85/winlator-app/blob/6179f856dc9b16f6c632e4d9ca2691180af0d181/app/src/main/cpp/vortekrenderer/src/request_handler.c)
  reconstructs native commands and delegates compute creation to an asynchronous
  manager. Both were design references only. PocketNT uses synchronous checked
  RPCs and lowers the six copy_commands2 operations to Vulkan 1.0 commands.
* ABI reference [Khronos Vulkan-Headers v1.3.296](https://github.com/KhronosGroup/Vulkan-Headers/blob/v1.3.296/registry/vk.xml).
  Windows pointer widths and size_t stay local. Pointer-free region records have
  size checks. The test compiles against independent NDK Vulkan headers.

## Limits

* Compute pipelines support plain stages and no pipeline cache, 255-byte entry
  names, up to 256 specialization entries and 32 KiB of data. Graphics-stage
  specialization and derivative pipelines are unsupported.
* The direct ICD provides core and KHR aliases. The extension strings for
  copy_commands2 and descriptor_update_template stay hidden. Transfer regions
  must fit a control message. Additional pNext payloads are rejected. Buffer
  updates up to 64 KiB are split at a four-byte boundary.
* Core descriptor types 0 through 10, up to 64 bindings, 256 immutable samplers
  per layout, 256 dynamic offsets, 4096 sets per allocation/free. Use the same
  layout handle for a pipeline, template and its sets. Use separate writes and
  copies per binding. Cross-binding updates, push descriptors, variable counts,
  update-after-bind and descriptor indexing are unsupported. Arrays are expanded
  per element. Updates are not transactional across calls.
* Mapping uses a guest shadow copied on map and unmap. Tests record commands,
  wait for queue completion, then map for readback. Persistent coherent mapping
  across GPU submissions and flush/invalidate semantics remain unverified.
  No MapMemoryFd optimization, async ring or global ICD registration.

## Testing

Run scripts/test_vk_bridge.sh with VK_STRESS_RUNS=20, VK_DRIVER_FILES pointing
to the Lavapipe ICD, VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation and
VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT.
The harness compares complete output to the device expectations. vk_objects
retains its 500 ms limit. vk_resources checks 32 computed words, two sets of
64 color pixels and 64 depth samples, including negative cases.
On real hardware use RUN-ALL.cmd and preserve logs/arm64.txt, logs/x64.txt
and logs/x86.txt. Check output against expected even when exit codes are zero.
