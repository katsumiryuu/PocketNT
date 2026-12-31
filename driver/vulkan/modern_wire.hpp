#pragma once

#include "../common/vk_protocol.hpp"
#include <cstring>
#include <type_traits>
#include <vector>

namespace pntvk::wire {

// All arrays are inline, with their counts in the preceding record. No host pointers,
// native size_t, dispatchable pointers, or unaligned loads on the control socket.
struct Writer {
    std::vector<u8> bytes;
    template<class T> bool put(const T& value) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        if (sizeof(T) > kMaxQueryBytes - bytes.size()) return false;
        const auto* p = reinterpret_cast<const u8*>(&value);
        bytes.insert(bytes.end(), p, p + sizeof(T));
        return true;
    }
};
struct Reader {
    const u8* p;
    u32 left;
    template<class T> bool get(T& value) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        if (left < sizeof(T)) return false;
        std::memcpy(&value, p, sizeof(T));
        p += sizeof(T);
        left -= sizeof(T);
        return true;
    }
};

enum ComputeOp : u32 { PipelineCreate, Dispatch, Indirect, ViewCreate, ViewDestroy };
struct Compute {
    u64 device, object, resource, offset, range;
    u32 op, x, y, z;
};
struct SpecEntry { u32 id, offset, size; };
static_assert(sizeof(Compute)==56 && sizeof(SpecEntry)==12);
enum TransferOp : u32 { ImageCopy, Blit, Resolve, Color, Depth, Fill, Update, ClearAttachments };
struct Transfer {
    u64 device, cmd, src, dst, offset, size;
    u32 op, src_layout, dst_layout, filter, value[4];
};
static_assert(sizeof(Transfer)==80);
struct TemplateCheck { u64 device, layout, set; u32 count, reserved; };
struct TemplateBinding { u32 binding, element, count, type; };
static_assert(sizeof(TemplateCheck)==32 && sizeof(TemplateBinding)==16);
struct DescriptorBatch { u64 device, pool; u32 count, release; };
struct DescriptorCopy { u64 device, src, dst; u32 sb, si, db, di, count, reserved; };
static_assert(sizeof(DescriptorBatch)==24 && sizeof(DescriptorCopy)==48);
struct SemCreate { u64 device, initial; u32 timeline, reserved; };
struct SemValue { u64 device, semaphore, value; };
struct SemWait { u64 device; u32 count, any; };
struct WaitPair { u64 semaphore, value; };
struct Result { i32 result; u32 reserved; u64 value; };
struct Batch { u64 device, fence; u32 count, sync2; };
struct Submit { u32 waits, commands, signals, timeline; }; // legacy value arrays: bit 0 wait, bit 1 signal
struct Semaphore { u64 handle, value, stage; };
struct Cmd { u64 handle; u32 mask, reserved; };
struct Dependency { u64 device, cmd; u32 operation, count; };
struct Barriers { u64 event; u32 flags, memory, buffers, images; };
struct Memory { u64 src_stage, src_access, dst_stage, dst_access; };
struct Buffer { Memory masks; u32 src_family, dst_family; u64 handle, offset, size; };
struct Image {
    Memory masks;
    u32 old_layout, new_layout, src_family, dst_family;
    u64 handle;
    u32 aspects, mip, levels, layer, layers, reserved;
};
enum EventOp : u32 { CreateEventObj, DestroyEventObj, Status, Set, Reset, ResetCmd, Barrier, SetCmd, WaitCmd };
struct Event { u64 device, handle, cmd, stage; u32 op, flags; };
enum QueryOp : u32 { Create, Destroy, HostReset, CmdReset, Begin, End, Timestamp, Timestamp2, Results, Copy, Describe };
struct Query {
    u64 device, pool, cmd, buffer, offset, stride, stage;
    u32 op, first, count, flags, type, statistics;
};
static_assert(sizeof(SemCreate)==24 && sizeof(SemValue)==24 && sizeof(SemWait)==16 && sizeof(WaitPair)==16);
static_assert(sizeof(Result)==16 && sizeof(Batch)==24 && sizeof(Submit)==16 && sizeof(Semaphore)==24 && sizeof(Cmd)==16);
static_assert(sizeof(Dependency)==24 && sizeof(Barriers)==24 && sizeof(Memory)==32 && sizeof(Buffer)==64 && sizeof(Image)==80);
static_assert(sizeof(Event)==40 && sizeof(Query)==80);

} // namespace pntvk::wire
