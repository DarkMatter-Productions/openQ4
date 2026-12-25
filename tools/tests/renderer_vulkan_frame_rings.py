#!/usr/bin/env python3
"""Exercise the production Vulkan frame rings against host-backed buffer pages."""

from pathlib import Path
import shutil
import subprocess
import tempfile

from filesystem_case_segments import function_body

ROOT = Path(__file__).resolve().parents[2]

SUPPORT = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#define ID_INLINE inline
using VkResult = int;
using VkBuffer = unsigned char *;
using VmaAllocation = VkBuffer;
using VkDeviceSize = size_t;
#define VK_NULL_HANDLE nullptr
constexpr int VK_SUCCESS = 0, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2;
constexpr int VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO = 1, VK_OBJECT_TYPE_BUFFER = 2;
constexpr unsigned VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT = 8;
constexpr unsigned VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT = 1;
constexpr unsigned VMA_ALLOCATION_CREATE_MAPPED_BIT = 2;
constexpr unsigned VMA_ALLOCATION_CREATE_NEVER_ALLOCATE_BIT = 4;
constexpr int VMA_MEMORY_USAGE_AUTO = 1, VMA_MEMORY_USAGE_AUTO_PREFER_HOST = 2;
using VkBufferUsageFlags = unsigned;
struct VkBufferCreateInfo { int sType; VkDeviceSize size; VkBufferUsageFlags usage; };
struct VmaAllocationCreateInfo { int usage; unsigned flags; };
struct VmaAllocationInfo { void *pMappedData; };
static const char *va(const char *, ...) { return ""; }
static void VK_Debug_SetObjectName(int, uint64_t, const char *) {}
constexpr int VK_BUFFER_USAGE_VERTEX_BUFFER_BIT = 1, VK_BUFFER_USAGE_INDEX_BUFFER_BIT = 2;
constexpr int VK_BUFFER_USAGE_STORAGE_BUFFER_BIT = 4;
template<class T> T Min(T a, T b) { return std::min(a,b); }
template<class T> T Max(T a, T b) { return std::max(a,b); }
struct { bool GetBool() const { return true; } } r_vkResourceProfile;
struct { size_t ringBytes, ringAllocations; } vkResourceProfile;
struct Console {
    int warnings = 0;
    void Warning(const char *, ...) { ++warnings; }
    void DPrintf(const char *, ...) {}
    void Printf(const char *, ...) {}
} output, *common = &output;
struct {
    int allocator;
    bool debugUtilsEnabled;
    struct { struct { unsigned maxStorageBufferRange = 128 << 20; } limits; } deviceProperties;
} vkCtx;
'''

BACKEND = r'''
struct { bool gpuSkinningAvailable = true; vkRing_t vertexRings[1], indexRings[1]; } vkExec;
int live, descriptorUpdates;
bool failAllocation;
VkBuffer failFlush;
std::vector<size_t> flushed;
static void VK_GpuSkinning_BindVertexRingDescriptor(int) { ++descriptorUpdates; }
bool poolFull;
int reuseRequests, hostRequests, normalRequests;
static VkResult vmaCreateBuffer(int, const VkBufferCreateInfo *buffer, const VmaAllocationCreateInfo *alloc,
        VkBuffer *handle, VmaAllocation *memory, VmaAllocationInfo *info) {
    assert(alloc->flags & VMA_ALLOCATION_CREATE_MAPPED_BIT);
    if (alloc->flags & VMA_ALLOCATION_CREATE_NEVER_ALLOCATE_BIT) {
        ++reuseRequests;
        if (poolFull) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    } else if (alloc->usage == VMA_MEMORY_USAGE_AUTO_PREFER_HOST) {
        ++hostRequests;
    } else {
        ++normalRequests;
    }
    if (failAllocation) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *handle = *memory = new unsigned char[buffer->size];
    info->pMappedData = *handle;
    ++live;
    return VK_SUCCESS;
}
static void vmaDestroyBuffer(int, VkBuffer buffer, VmaAllocation) {
    delete[] buffer;
    --live;
}
static VkResult vmaFlushAllocation(int, VkBuffer buffer, size_t offset, size_t bytes) {
    assert(offset == 0);
    flushed.push_back(bytes);
    return buffer == failFlush ? -1 : VK_SUCCESS;
}
'''

CHECKS = r'''
int main() {
    auto &v = vkExec.vertexRings[0];
    assert(VK_Ring_Create(v, VK_VERTEX_RING_INITIAL_BYTES, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT));
    std::vector<unsigned char> batch(768000, 42);
    const int old = VK_Ring_Alloc(v, batch.data(), 64, 16);
    v.cursor = 16773632; // q4dm1, immediately before the retained scope batch
    const int checkpoint = v.cursor;
    const int offset = VK_Ring_Alloc(v, batch.data(), batch.size(), 16);
    VkDeviceSize local;
    assert(normalRequests == 1 && reuseRequests == 1 && hostRequests == 0);
    assert(offset == v.capacity && live == 2 && v.growRequested && !output.warnings);
    assert(VK_Ring_Stream(v, old, local) == v.buffer && local == 0 && *v.buffer == 42);
    assert(VK_Ring_Stream(v, offset, local) == v.next->buffer && local == 0);
    assert(!memcmp(v.next->mapped, batch.data(), batch.size()));
    const int end = v.cursor;
    assert(VK_Ring_Reserve(v, 16, 16) == -1 && v.cursor == end);
    assert(VK_Ring_Flush(v) == VK_SUCCESS);
    assert((flushed == std::vector<size_t>{16777216, 768000}));
    failFlush = v.next->buffer;
    assert(VK_Ring_Flush(v) == -1);
    failFlush = nullptr;

    // Speculative draws can rewind into the original page, then reuse the tail.
    v.cursor = checkpoint;
    flushed.clear();
    assert(VK_Ring_Flush(v) == VK_SUCCESS && flushed.size() == 1);
    assert(VK_Ring_Alloc(v, batch.data(), 768000, 16) == offset && live == 2);
    v.cursor = 2 * v.capacity - 4;
    const int next = VK_Ring_Alloc(v, batch.data(), 13, 16);
    assert(next == 2 * v.capacity && live == 3);
    assert(VK_Ring_Stream(v, next, local) == v.next->next->buffer && local == 0);
    assert(VK_Ring_Alloc(v, batch.data(), 4, 16) == next + 16);
    assert(VK_Ring_Alloc(v, batch.data(), SIZE_MAX, 16) == -1 && v.cursor == next + 20);
    VK_Ring_MaybeGrowVertexRing(0);
    assert(!v.next && live == 1 && v.capacity >= next + 20 && descriptorUpdates == 1);
    vmaDestroyBuffer(0, v.buffer, v.allocation);

    auto &i = vkExec.indexRings[0];
    assert(VK_Ring_Create(i, VK_INDEX_RING_INITIAL_BYTES, VK_BUFFER_USAGE_INDEX_BUFFER_BIT));
    i.cursor = i.capacity;
    poolFull = true;
    failAllocation = true;
    assert(VK_Ring_Alloc(i, batch.data(), 4, 4) == -1 && !i.next && i.cursor == i.capacity);
    failAllocation = false;
    assert(VK_Ring_Alloc(i, batch.data(), 4, 4) == i.capacity);
    assert(hostRequests == 2 && normalRequests == 3);
    assert(VK_Ring_Stream(i, i.capacity, local) == i.next->buffer && local == 0);
    // Fill the remaining pages through the exact index budget.
    i.cursor = i.capacity * 2;
    while (i.cursor < VK_INDEX_RING_BYTES) {
        const int bytes = std::min(512 * 1024, VK_INDEX_RING_BYTES - i.cursor);
        assert(VK_Ring_Alloc(i, batch.data(), bytes, 4) >= 0);
    }
    assert(i.cursor == VK_INDEX_RING_BYTES);
    assert(VK_Ring_Alloc(i, batch.data(), 4, 4) == -1 && i.cursor == VK_INDEX_RING_BYTES);
    VK_Ring_MaybeGrowIndexRing(0);
    assert(!i.next && live == 1 && descriptorUpdates == 1);
    vmaDestroyBuffer(0, i.buffer, i.allocation);
    assert(live == 0);
}
'''


def main():
    source = (ROOT / 'src/renderer/Vulkan/vk_GuiExecutor.cpp').read_text(encoding='utf-8')
    constants = [line for line in source.splitlines()
                 if line.startswith(('static const int VK_VERTEX_RING_', 'static const int VK_INDEX_RING_'))]
    ring = source[source.index('typedef struct vkRing_s {'):source.index('} vkRing_t;') + len('} vkRing_t;')]
    signatures = (
        'static bool VK_Ring_Create(',
        'static bool VK_Ring_CountOverflowFrame(', 'static const char *VK_Ring_Label(',
        'static vkRing_t *VK_Ring_UploadPage(', 'static bool VK_Ring_ValidCursor(',
        'static VkResult VK_Ring_Flush(', 'static int VK_Ring_Alloc(', 'static int VK_Ring_Reserve(',
        'static ID_INLINE VkBuffer VK_Ring_Stream(', 'static void VK_Ring_ReleasePages(',
        'static void VK_Ring_MaybeGrowVertexRing(', 'static void VK_Ring_MaybeGrowIndexRing(',
    )
    functions = [function_body(source, signature) for signature in signatures]
    fixture = '\n'.join([SUPPORT, *constants, ring, BACKEND, *functions, CHECKS])
    compiler = next((path for name in ('clang++', 'g++', 'c++') if (path := shutil.which(name))), None)
    if not compiler:
        raise RuntimeError('C++ compiler required')
    (ROOT / '.tmp').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='vulkan-rings-', dir=ROOT / '.tmp') as folder:
        cpp, binary = Path(folder) / 'rings.cpp', Path(folder) / 'rings.exe'
        cpp.write_text(fixture, encoding='utf-8')
        subprocess.run([compiler, '-std=c++17', str(cpp), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
    print('Vulkan frame ring allocation, binding, flushing, rollback and retirement passed')


if __name__ == '__main__':
    main()
