#!/usr/bin/env python3
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/win32u/vulkan.c').read_text()


def function(marker):
    start = source.index(marker)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + '\n'


fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <windef.h>
#include <winbase.h>
#include <wine/vulkan.h>
#define TRACE(...) ((void)0)
#define FIXME(...) ((void)0)
#define ERR(...) ((void)0)
#undef GetCurrentProcess
#define GetCurrentProcess() ((HANDLE)-1)
typedef LONG NTSTATUS;
static struct { int WowTebOffset; } teb;
#define NtCurrentTeb() (&teb)
static ULONG_PTR zero_bits;
static uintptr_t host_limit;
static unsigned allocations, frees, maps, unmaps;
static unsigned device_allocations;
static NTSTATUS allocation_result;
static VkResult properties_result, map_result;
static VkResult device_allocation_result;
static uint32_t host_type_bits = 1;
static void *allocation_pointer = (void *)0x30000000, *driver_pointer;
static LONG nx_host_import_logs;
struct vulkan_physical_device {
    uint32_t external_memory_align, map_placed_align;
    VkPhysicalDeviceMemoryProperties memory_properties;
} physical;
struct vulkan_device {
    struct vulkan_physical_device *physical_device;
    struct { VkDevice device; } host;
    PFN_vkGetMemoryHostPointerPropertiesEXT p_vkGetMemoryHostPointerPropertiesEXT;
    PFN_vkAllocateMemory p_vkAllocateMemory;
    PFN_vkFreeMemory p_vkFreeMemory;
    VkDeviceMemory nx_image_block;
    uint32_t nx_image_type, nx_image_requests;
    PFN_vkMapMemory p_vkMapMemory;
    PFN_vkMapMemory2KHR p_vkMapMemory2KHR;
    PFN_vkUnmapMemory p_vkUnmapMemory;
} device;
struct device_memory {
    struct { struct { VkDeviceMemory device_memory; } host; } obj;
    VkDeviceSize size;
    void *vm_map;
    struct vulkan_device *cached_device;
    struct device_memory *cached_next;
} memory;
static unsigned cache_ops;
static void armDCacheFlush(void *addr, size_t size)
{
    assert(addr == (void *)0x12f90000 && size == 4194304);
    ++cache_ops;
}
static struct device_memory *nx_cached_maps;
static pthread_mutex_t nx_cached_lock = PTHREAD_MUTEX_INITIALIZER;
static struct vulkan_device *vulkan_device_from_handle(VkDevice d)
{ assert(d == (VkDevice)1); return &device; }
static struct device_memory *device_memory_from_handle(VkDeviceMemory m)
{ assert(m == (VkDeviceMemory)2); return &memory; }
static void horizon_get_address_space_limits(void **start, void **limit)
{ *start = (void *)0x200000; *limit = (void *)host_limit; }
static unsigned native_requests, native_frees;
static VkResult native_alloc(VkDevice d, const VkMemoryAllocateInfo *info,
                             const VkAllocationCallbacks *cb, VkDeviceMemory *out)
{
    assert(d == (VkDevice)3 && !cb && info->allocationSize == 64 * 1048576);
    native_requests++;
    *out = (VkDeviceMemory)123;
    return VK_SUCCESS;
}
static void native_free(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *cb)
{
    assert(d == (VkDevice)3 && !cb && m == (VkDeviceMemory)123);
    native_frees++;
}
static void nx_vk_trace(const char *format, ...) { (void)format; }
static BOOL nx_memory_log_failure(void) { return TRUE; }
static size_t host_free, free_queries;
static size_t wine_nx_native_heap_free_exact(void) { ++free_queries; return host_free; }
static BOOL eager, last_allocation_eager;
static BOOL horizon_set_eager_anonymous_mappings(BOOL enabled)
{
    BOOL previous = eager;
    eager = enabled;
    return previous;
}
static NTSTATUS NtAllocateVirtualMemory(HANDLE process, void **p, ULONG_PTR bits,
                                        SIZE_T *size, ULONG type, ULONG protect)
{
    assert(process == GetCurrentProcess() && !*p && bits == zero_bits);
    assert(*size && type == MEM_COMMIT && protect == PAGE_READWRITE);
    last_allocation_eager = eager;
    allocations++;
    if (!allocation_result) *p = allocation_pointer;
    return allocation_result;
}
static NTSTATUS NtFreeVirtualMemory(HANDLE process, void **p, SIZE_T *size, ULONG type)
{
    assert(process == GetCurrentProcess() && *p == allocation_pointer);
    assert(!*size && type == MEM_RELEASE);
    frees++;
    *p = NULL;
    return 0;
}
static VkResult host_properties(VkDevice d, VkExternalMemoryHandleTypeFlagBits type,
                                const void *p, VkMemoryHostPointerPropertiesEXT *props)
{
    assert(d == (VkDevice)3 && type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT);
    assert(p == allocation_pointer && last_allocation_eager && !eager);
    props->memoryTypeBits = host_type_bits;
    return properties_result;
}
static VkResult host_map(VkDevice d, VkDeviceMemory m, VkDeviceSize offset,
                         VkDeviceSize size, VkMemoryMapFlags flags, void **p)
{
    assert(d == (VkDevice)3 && m == (VkDeviceMemory)4);
    (void)offset; (void)size; (void)flags;
    maps++;
    if (!map_result) *p = driver_pointer;
    return map_result;
}
static VkResult host_map2(VkDevice d, const VkMemoryMapInfoKHR *info, void **p)
{
    VkResult res = host_map(d, info->memory, info->offset, info->size, info->flags, p);
    if (!res && info->pNext)
    {
        const VkMemoryMapPlacedInfoEXT *placed = info->pNext;
        assert(placed->sType == VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT);
        assert(info->flags & VK_MEMORY_MAP_PLACED_BIT_EXT);
        *p = placed->pPlacedAddress;
    }
    return res;
}
static void host_unmap(VkDevice d, VkDeviceMemory m)
{ assert(d == (VkDevice)3 && m == (VkDeviceMemory)4); unmaps++; }
static VkMemoryDedicatedAllocateInfo retry_resource = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
static VkMemoryAllocateFlagsInfo retry_flags = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                                .pNext = &retry_resource};
static VkResult host_allocate(VkDevice d, const VkMemoryAllocateInfo *info,
                              const VkAllocationCallbacks *callbacks, VkDeviceMemory *m)
{
    const VkImportMemoryHostPointerInfoEXT *imported = info->pNext;
    assert(d == (VkDevice)3 && !callbacks);
    assert(imported && imported->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT);
    assert(imported->pHostPointer == allocation_pointer && info->allocationSize == 256 * 1048576);
    assert(imported->pNext == &retry_flags && retry_flags.pNext == &retry_resource);
    assert(!(retry_flags.flags & VK_MEMORY_ALLOCATE_ZERO_INITIALIZE_BIT_EXT));
    if (retry_resource.buffer) assert(retry_flags.flags == VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT);
    device_allocations++;
    if (!device_allocation_result) *m = (VkDeviceMemory)4;
    return device_allocation_result;
}
'''

fixture += 'static VkDeviceSize nx_vulkan_host_reserve;\n'
for marker in ('void wine_nx_vulkan_set_host_reserve(',
               'static BOOL nx_vulkan_preserve_host_memory(',
               'static BOOL nx_uses_32bit_address_space(',
               'static BOOL nx_driver_maps_preferred(',
               'static BOOL nx_can_import_fragmented_memory(',
               'static BOOL nx_image_block_request(',
               'static VkResult nx_image_block_retry(',
               'static void nx_trim_image_block(',
               'static void nx_cache_mapping(',
               'void wine_nx_vk_sync_cached(',
               'static BOOL nx_cached_buffer_type(',
               'static VkResult import_external_host_memory(',
               'static VkResult allocate_external_host_memory(',
               'static VkResult win32u_vkMapMemory2KHR(',
               'static VkResult win32u_vkMapMemory('):
    fixture += function(marker)

fixture += r'''
static VkResult retry_fragmented_allocation(VkResult res, unsigned *attempts, BOOL *reclaim)
{
    struct vulkan_device *device = vulkan_device_from_handle((VkDevice)1);
    VkMemoryAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .allocationSize = 256 * 1048576, .pNext = &retry_flags};
    VkMemoryAllocateInfo *alloc_info = &info;
    VkImportMemoryHostPointerInfoEXT host_pointer_info = {0};
    VkDeviceMemory host_device_memory = VK_NULL_HANDLE;
    uint32_t mem_flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    BOOL host_import_retry = nx_can_import_fragmented_memory(alloc_info);
    BOOL reclaim_host_memory = TRUE;
    unsigned alloc_attempts = 1;
    void *mapping = NULL;
'''
fixture += function('    if (host_import_retry && (res == VK_ERROR_OUT_OF_HOST_MEMORY')
fixture += r'''
    memory.vm_map = mapping;
    *attempts = alloc_attempts;
    *reclaim = reclaim_host_memory;
    return res;
}
'''

fixture += r'''
int main(int argc, char **argv)
{
    assert(argc == 2);
    const VkDeviceSize mib = UINT64_C(1048576);
    assert(!nx_vulkan_preserve_host_memory(256 * mib) && !free_queries);
    wine_nx_vulkan_set_host_reserve(192);
    assert(!nx_vulkan_preserve_host_memory(32 * mib) && !free_queries);
    host_free = 256 * mib;
    assert(nx_vulkan_preserve_host_memory(128 * mib));
    assert(!nx_vulkan_preserve_host_memory(64 * mib));
    host_free = 63 * mib;
    assert(nx_vulkan_preserve_host_memory(64 * mib));
    host_limit = strtoull(argv[1], NULL, 0);
    physical.external_memory_align = 4096;
    physical.memory_properties.memoryTypeCount = 1;
    physical.memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    device.physical_device = &physical;
    device.host.device = (VkDevice)3;
    device.p_vkGetMemoryHostPointerPropertiesEXT = host_properties;
    device.p_vkAllocateMemory = host_allocate;
    device.p_vkMapMemory = host_map;
    device.p_vkUnmapMemory = host_unmap;
    memory.obj.host.device_memory = (VkDeviceMemory)4;
    memory.size = 65536;

    for (unsigned wow64 = 0; wow64 < 2; wow64++)
    {
        teb.WowTebOffset = wow64 ? 0x2000 : 0;
        zero_bits = wow64 ? UINT32_MAX : 0;
        assert(nx_driver_maps_preferred() == (!wow64 || host_limit <= 0x100000000ULL));
        VkMemoryAllocateFlagsInfo flags = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
        VkMemoryOpaqueCaptureAddressAllocateInfo capture = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO};
        VkMemoryDedicatedAllocateInfo dedicated = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        VkMemoryAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &flags};
        assert(nx_can_import_fragmented_memory(&info) == (!wow64 && host_limit > 0x100000000ULL));
        flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        assert(nx_can_import_fragmented_memory(&info) == (!wow64 && host_limit > 0x100000000ULL));
        flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT;
        assert(!nx_can_import_fragmented_memory(&info));
        flags.flags = VK_MEMORY_ALLOCATE_ZERO_INITIALIZE_BIT_EXT;
        assert(nx_can_import_fragmented_memory(&info) == (!wow64 && host_limit > 0x100000000ULL));
        info.pNext = &capture;
        capture.opaqueCaptureAddress = 65536;
        assert(!nx_can_import_fragmented_memory(&info));
        info.pNext = &dedicated;
        assert(nx_can_import_fragmented_memory(&info) == (!wow64 && host_limit > 0x100000000ULL));
        dedicated.image = (VkImage)1;
        assert(nx_can_import_fragmented_memory(&info) == (!wow64 && host_limit > 0x100000000ULL));
        dedicated.image = VK_NULL_HANDLE;
        dedicated.buffer = (VkBuffer)1;
        assert(nx_can_import_fragmented_memory(&info) == (!wow64 && host_limit > 0x100000000ULL));
        dedicated.sType = VK_STRUCTURE_TYPE_DEDICATED_ALLOCATION_MEMORY_ALLOCATE_INFO_NV;
        assert(!nx_can_import_fragmented_memory(&info));
        dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO_TENSOR_ARM;
        assert(!nx_can_import_fragmented_memory(&info));
        for (unsigned modern = 0; modern < 2; modern++)
        {
            void *p = NULL;
            device.p_vkMapMemory2KHR = modern ? host_map2 : NULL;
            driver_pointer = (void *)0x1a2210000ULL;
            unmaps = 0;
            VkResult res = win32u_vkMapMemory((VkDevice)1, (VkDeviceMemory)2, 0, VK_WHOLE_SIZE, 0, &p);
            assert(res == (wow64 ? VK_ERROR_MEMORY_MAP_FAILED : VK_SUCCESS));
            assert(p == (wow64 ? NULL : driver_pointer) && unmaps == wow64);
            driver_pointer = (void *)0x20000000;
            assert(win32u_vkMapMemory((VkDevice)1, (VkDeviceMemory)2, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS);
            assert(p == driver_pointer);
            driver_pointer = (void *)0xfffff000;
            assert(win32u_vkMapMemory((VkDevice)1, (VkDeviceMemory)2, 0, 4096, 0, &p) == VK_SUCCESS);
            res = win32u_vkMapMemory((VkDevice)1, (VkDeviceMemory)2, 0, 4097, 0, &p);
            assert(res == (wow64 ? VK_ERROR_MEMORY_MAP_FAILED : VK_SUCCESS));
            map_result = VK_ERROR_DEVICE_LOST;
            unmaps = 0;
            assert(win32u_vkMapMemory((VkDevice)1, (VkDeviceMemory)2, 0, 4096, 0, &p) == map_result);
            assert(!unmaps);
            map_result = VK_SUCCESS;
        }
    }

    teb.WowTebOffset = 0x2000;
    zero_bits = UINT32_MAX;
    VkMemoryAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 8192};
    VkImportMemoryHostPointerInfoEXT imported = {0};
    assert(allocate_external_host_memory(&device, &alloc, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, &imported) == VK_SUCCESS);
    assert(imported.pHostPointer == allocation_pointer && alloc.pNext == &imported && !frees);
    memory.vm_map = imported.pHostPointer;
    void *p = NULL;
    maps = unmaps = 0;
    assert(win32u_vkMapMemory((VkDevice)1, (VkDeviceMemory)2, 4096, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS);
    assert(p == (char *)allocation_pointer + 4096 && !maps && !unmaps);
    memory.vm_map = (void *)0x1a2210000ULL;
    assert(win32u_vkMapMemory((VkDevice)1, (VkDeviceMemory)2, 0, VK_WHOLE_SIZE, 0, &p) == VK_ERROR_MEMORY_MAP_FAILED);
    assert(!p && !unmaps && memory.vm_map);
    memory.vm_map = NULL;

    alloc.pNext = NULL;
    imported = (VkImportMemoryHostPointerInfoEXT){0};
    properties_result = VK_ERROR_INVALID_EXTERNAL_HANDLE;
    assert(allocate_external_host_memory(&device, &alloc, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, &imported) == properties_result);
    assert(frees == 1 && !imported.pHostPointer && !alloc.pNext);
    properties_result = VK_SUCCESS;
    host_type_bits = 0;
    assert(allocate_external_host_memory(&device, &alloc, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, &imported) == VK_SUCCESS);
    assert(frees == 2 && !imported.pHostPointer && !alloc.pNext);
    allocation_result = 1;
    assert(allocate_external_host_memory(&device, &alloc, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, &imported) == VK_ERROR_OUT_OF_HOST_MEMORY);
    assert(frees == 2 && !imported.pHostPointer && last_allocation_eager && !eager);
    allocation_result = 0;

    physical.map_placed_align = 4096;
    device.p_vkMapMemory2KHR = host_map2;
    allocation_pointer = (void *)0xffff0000;
    assert(win32u_vkMapMemory((VkDevice)1, (VkDeviceMemory)2, 4096, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS);
    assert(p == (void *)0xffff1000 && memory.vm_map == allocation_pointer);
    memory.vm_map = NULL;
    map_result = VK_ERROR_MEMORY_MAP_FAILED;
    assert(win32u_vkMapMemory((VkDevice)1, (VkDeviceMemory)2, 0, VK_WHOLE_SIZE, 0, &p) == map_result);
    assert(frees == 3 && !memory.vm_map);

    if (host_limit > 0x100000000ULL)
    {
        unsigned attempts;
        BOOL reclaim;
        zero_bits = 0;
        teb.WowTebOffset = 0;
        allocation_pointer = (void *)0x1a2210000ULL;
        host_type_bits = 1;
        assert(retry_fragmented_allocation(VK_SUCCESS, &attempts, &reclaim) == VK_SUCCESS);
        assert(!device_allocations && !memory.vm_map && attempts == 1 && reclaim);
        assert(retry_fragmented_allocation(VK_ERROR_DEVICE_LOST, &attempts, &reclaim) == VK_ERROR_DEVICE_LOST);
        assert(!device_allocations && !memory.vm_map);
        assert(retry_fragmented_allocation(VK_ERROR_OUT_OF_HOST_MEMORY, &attempts, &reclaim) == VK_SUCCESS);
        assert(device_allocations == 1 && memory.vm_map == allocation_pointer && attempts == 2 && !reclaim);
        SIZE_T size = 0;
        NtFreeVirtualMemory(GetCurrentProcess(), &memory.vm_map, &size, MEM_RELEASE);
        assert(frees == 4);
        device_allocation_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        assert(retry_fragmented_allocation(VK_ERROR_OUT_OF_HOST_MEMORY, &attempts, &reclaim) == device_allocation_result);
        assert(device_allocations == 2 && memory.vm_map == allocation_pointer && attempts == 2 && !reclaim);
        NtFreeVirtualMemory(GetCurrentProcess(), &memory.vm_map, &size, MEM_RELEASE);
        assert(frees == 5);
        host_type_bits = 0;
        assert(retry_fragmented_allocation(VK_ERROR_OUT_OF_HOST_MEMORY, &attempts, &reclaim) == VK_ERROR_OUT_OF_HOST_MEMORY);
        assert(device_allocations == 2 && !memory.vm_map && attempts == 1 && reclaim && frees == 6);
        allocation_result = 1;
        assert(retry_fragmented_allocation(VK_ERROR_OUT_OF_HOST_MEMORY, &attempts, &reclaim) == VK_ERROR_OUT_OF_HOST_MEMORY);
        assert(device_allocations == 2 && !memory.vm_map && attempts == 1 && reclaim && frees == 6);
        assert(retry_fragmented_allocation(VK_ERROR_OUT_OF_DEVICE_MEMORY, &attempts, &reclaim) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
        assert(device_allocations == 2 && !memory.vm_map && attempts == 1 && frees == 6);
        allocation_result = 0;
        host_type_bits = 1;
        device_allocation_result = VK_SUCCESS;
        retry_resource.buffer = (VkBuffer)1;
        retry_flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT | VK_MEMORY_ALLOCATE_ZERO_INITIALIZE_BIT_EXT;
        assert(retry_fragmented_allocation(VK_ERROR_OUT_OF_DEVICE_MEMORY, &attempts, &reclaim) == VK_SUCCESS);
        assert(device_allocations == 3 && memory.vm_map == allocation_pointer && attempts == 2 && !reclaim);
        NtFreeVirtualMemory(GetCurrentProcess(), &memory.vm_map, &size, MEM_RELEASE);
        assert(frees == 7);
        assert(retry_flags.flags == (VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT | VK_MEMORY_ALLOCATE_ZERO_INITIALIZE_BIT_EXT));
        retry_resource.buffer = VK_NULL_HANDLE;
        retry_resource.image = (VkImage)1;
        device_allocation_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        assert(retry_fragmented_allocation(VK_ERROR_OUT_OF_DEVICE_MEMORY, &attempts, &reclaim) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
        assert(device_allocations == 4 && attempts == 2 && memory.vm_map == allocation_pointer);
        assert(retry_flags.flags & VK_MEMORY_ALLOCATE_ZERO_INITIALIZE_BIT_EXT);
        NtFreeVirtualMemory(GetCurrentProcess(), &memory.vm_map, &size, MEM_RELEASE);
        retry_flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT;
        assert(retry_fragmented_allocation(VK_ERROR_OUT_OF_DEVICE_MEMORY, &attempts, &reclaim) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
        assert(device_allocations == 4 && attempts == 1 && !memory.vm_map && frees == 8);

        /* The host exposes only the cached type for an ordinary UMA block. */
        const uint32_t uma = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                             VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        physical.memory_properties.memoryTypeCount = 3;
        VkMemoryType *types = physical.memory_properties.memoryTypes;
        types[1] = (VkMemoryType){uma, 0};
        types[2] = (VkMemoryType){uma | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0};
        host_type_bits = 1u << 2;
        retry_flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        alloc = (VkMemoryAllocateInfo){.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                      .memoryTypeIndex=1, .allocationSize=64*mib, .pNext=&retry_flags};
        imported = (VkImportMemoryHostPointerInfoEXT){0};
        assert(allocate_external_host_memory(&device,&alloc,uma,&imported)==VK_ERROR_FEATURE_NOT_PRESENT);
        retry_resource.image = VK_NULL_HANDLE;
        types[2].heapIndex = 1;
        assert(allocate_external_host_memory(&device,&alloc,uma,&imported)==VK_ERROR_FEATURE_NOT_PRESENT);
        types[2].heapIndex = 0;
        types[2].propertyFlags &= ~VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        assert(allocate_external_host_memory(&device,&alloc,uma,&imported)==VK_ERROR_FEATURE_NOT_PRESENT);
        assert(frees == 11 && alloc.memoryTypeIndex == 1 && !imported.pHostPointer);
        types[2].propertyFlags |= VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        assert(allocate_external_host_memory(&device,&alloc,uma,&imported)==VK_SUCCESS);
        assert(alloc.memoryTypeIndex==2 && alloc.allocationSize==64*mib && alloc.pNext==&imported);
        assert(imported.pHostPointer==allocation_pointer && imported.pNext==&retry_flags);
        NtFreeVirtualMemory(GetCurrentProcess(), &imported.pHostPointer, &size, MEM_RELEASE);
        assert(frees == 12);

        /* A host-import success was followed by an unsupported tiled image
         * bind. Keep these allocation and memory type flags unchanged. */
        const uint32_t local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        types[0] = (VkMemoryType){local, 0};
        types[2].propertyFlags &= ~VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        imported = (VkImportMemoryHostPointerInfoEXT){0};
        alloc.memoryTypeIndex = 0;
        alloc.pNext = &retry_flags;
        assert(allocate_external_host_memory(&device,&alloc,local,&imported)==VK_ERROR_FEATURE_NOT_PRESENT);
        assert(!nx_image_block_request(&alloc,local));
        retry_flags.flags = VK_MEMORY_ALLOCATE_ZERO_INITIALIZE_BIT_EXT;
        retry_resource.image = (VkImage)1;
        assert(!nx_image_block_request(&alloc,local));
        retry_resource.image = VK_NULL_HANDLE;
        assert(nx_image_block_request(&alloc,local));
        host_free = 3000*mib;
        device.p_vkAllocateMemory = native_alloc;
        device.p_vkFreeMemory = native_free;
        VkDeviceMemory out = (VkDeviceMemory)42;
        VkResult oom = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        for(int i=0;i<4;i++) {
            assert(nx_image_block_retry(&device,&alloc,local,VK_SUCCESS,&out)==VK_SUCCESS);
            assert(native_requests == (i>0) && out == (VkDeviceMemory)42);
        }
        assert(nx_image_block_retry(&device,&alloc,local,VK_ERROR_DEVICE_LOST,&out)==VK_ERROR_DEVICE_LOST);
        assert(nx_image_block_retry(&device,&alloc,local,oom,&out)==VK_SUCCESS);
        assert(out == (VkDeviceMemory)123 && !native_frees && !device.nx_image_block);
        assert(nx_image_block_retry(&device,&alloc,local,oom,&out)==oom);
        device.nx_image_requests = 1;
        assert(nx_image_block_retry(&device,&alloc,local,VK_SUCCESS,&out)==VK_SUCCESS);
        alloc.memoryTypeIndex = 1;
        assert(nx_image_block_retry(&device,&alloc,uma,oom,&out)==VK_SUCCESS);
        assert(native_requests==3 && native_frees==1 && !device.nx_image_block);
        device.nx_image_requests = 1;
        host_free = 512*mib;
        alloc.memoryTypeIndex = 0;
        assert(nx_image_block_retry(&device,&alloc,local,VK_SUCCESS,&out)==VK_SUCCESS);
        assert(native_requests==3 && !device.nx_image_block);
    }
    /* The unused native image reserve must be returned exactly once,
     * even if the driver doesn't see an OOM before Wine does. */
    device.p_vkFreeMemory = native_free;
    device.nx_image_block = (VkDeviceMemory)123;
    unsigned before = native_frees;
    host_free = 1024*mib;
    nx_trim_image_block(&device);
    assert(native_frees == before && device.nx_image_block);
    host_free = 810*mib;
    nx_trim_image_block(&device);
    nx_trim_image_block(&device);
    assert(native_frees == before+1 && !device.nx_image_block);

    /* Replay Celeste's low 4 MiB upload buffer on a wide host. */
    if (host_limit > 0x100000000ULL) {
        zero_bits = UINT32_MAX;
        teb.WowTebOffset = 0x2000;
        allocation_pointer = (void *)0x12f90000;
        physical.map_placed_align = 0;
        physical.memory_properties.memoryTypeCount = 3;
        VkMemoryType *types = physical.memory_properties.memoryTypes;
        types[1] = (VkMemoryType){7,0};
        types[2] = (VkMemoryType){11,1};
        host_type_bits = 4;
        alloc = (VkMemoryAllocateInfo){.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                      .memoryTypeIndex=1, .allocationSize=4*mib};
        imported = (VkImportMemoryHostPointerInfoEXT){0};
        assert(!nx_cached_buffer_type(&physical.memory_properties,4,&alloc,7));
        types[2].heapIndex = 0;
        alloc.pNext = &retry_resource;
        retry_resource.image = (VkImage)1;
        assert(!nx_cached_buffer_type(&physical.memory_properties,4,&alloc,7));
        alloc.pNext = NULL;
        assert(!nx_cached_buffer_type(&physical.memory_properties,0,&alloc,7));
        assert(allocate_external_host_memory(&device,&alloc,7,&imported)==VK_SUCCESS);
        assert(alloc.memoryTypeIndex==2 && imported.pHostPointer==allocation_pointer && cache_ops==1);
        memory.cached_device = &device;
        memory.size = alloc.allocationSize;
        memory.vm_map = imported.pHostPointer;
        assert(win32u_vkMapMemory((VkDevice)1,(VkDeviceMemory)2,0,VK_WHOLE_SIZE,0,&p)==VK_SUCCESS);
        assert(p==allocation_pointer && cache_ops==2 && nx_cached_maps==&memory);
        struct vulkan_device other = {0};
        wine_nx_vk_sync_cached(&other);
        assert(cache_ops==2);
        wine_nx_vk_sync_cached(&device);
        assert(cache_ops==3);
        nx_cache_mapping(&memory,FALSE);
        nx_cache_mapping(&memory,FALSE);
        wine_nx_vk_sync_cached(&device);
        assert(cache_ops==4 && !nx_cached_maps);
    }
    puts("Vulkan: guest-width policy, imports, fragmented allocation recovery, mapping APIs and failure cleanup passed");
}
'''

# Persistent DXVK mappings must be synchronized even with the timeline
# semaphore and Submit2 entry points. Cover the generated 32-bit thunks.
thunks = (root / 'dlls/winevulkan/vulkan_thunks.c').read_text()
for name in ('vkGetFenceStatus','vkWaitForFences','vkWaitSemaphores','vkWaitSemaphoresKHR',
             'vkGetSemaphoreCounterValue','vkGetSemaphoreCounterValueKHR','vkQueueWaitIdle','vkDeviceWaitIdle'):
    body = thunks.split('static NTSTATUS thunk32_' + name + '(', 1)[1].split('return STATUS_SUCCESS;', 1)[0]
    hook = 'NX_VK_SYNC_QUEUE(params)' if name == 'vkQueueWaitIdle' else 'NX_VK_SYNC_DEVICE(params)'
    assert body.index('params->result = ') < body.index(hook)
for name in ('vkQueuePresentKHR','vkQueueSubmit','vkQueueSubmit2','vkQueueSubmit2KHR',
             'vkAcquireNextImageKHR','vkWaitForFences','vkWaitSemaphores','vkWaitSemaphoresKHR','vkMapMemory'):
    body = thunks.split('static NTSTATUS thunk32_' + name + '(', 1)[1].split('return STATUS_SUCCESS;', 1)[0]
    detail = body.split('NX_GPU_BEGIN(' + name + ', ', 1)[1].split(');', 1)[0]
    assert detail in ('0','params->timeout','params->submitCount','params->size')
    assert body.index('NX_GPU_BEGIN(') < body.index('params->result = ') < body.index('NX_GPU_END(' + name + ', params->result)')
for fn, dispatch in [('win32u_vkQueueSubmit','device->p_vkQueueSubmit('),('queue_submit','p_vkQueueSubmit2(')]:
    body = function('static VkResult ' + fn + '(')
    assert body.index('wine_nx_vk_sync_cached( queue->device )') < body.index('res = ' + dispatch)
assert 'nx_cache_mapping( memory, FALSE )' in function('static VkResult win32u_vkUnmapMemory2KHR(')
assert 'nx_cache_mapping( memory, FALSE )' in function('static void win32u_vkFreeMemory(')
allocation = function('static VkResult win32u_vkAllocateMemory(')
assert '!nx_driver_maps_preferred() &&' in allocation
assert 'allocate_external_host_memory( device, alloc_info, mem_flags, &host_pointer_info )' in allocation
with tempfile.TemporaryDirectory(prefix='vulkan-wow64-mapping-') as directory:
    directory = Path(directory)
    (directory / 'test.c').write_text(fixture)
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-D__SWITCH__', '-D__SWITCH2__', '-DWINE_NX_SWAP_POC', '-D_WIN64', '-DWINE_UNIX_LIB',
                    '-D__WINESRC__', '-I', str(root / 'include'), str(directory / 'test.c'),
                    '-o', str(directory / 'test')], check=True)
    for limit in ('0x100000000', '0x1000000000', '0x8000000000'):
        subprocess.run([str(directory / 'test'), limit], check=True)
