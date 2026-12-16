/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
#ifdef __SWITCH2__
extern void wine_nx_vk_sync_cached(struct vulkan_device *device);
#define NX_VK_SYNC_DEVICE(p) do { if ((p)->result == VK_SUCCESS) \
    wine_nx_vk_sync_cached(vulkan_device_from_handle((VkDevice)UlongToPtr((p)->device))); } while (0)
#define NX_VK_SYNC_QUEUE(p) do { if ((p)->result == VK_SUCCESS) \
    wine_nx_vk_sync_cached(vulkan_queue_from_handle((VkQueue)UlongToPtr((p)->queue))->device); } while (0)
#else
#define NX_VK_SYNC_DEVICE(p)
#define NX_VK_SYNC_QUEUE(p)
#endif
#ifdef __SWITCH2__
#define NX_PIPELINE_CACHE(p) ((p)->pipelineCache ? (p)->pipelineCache : vulkan_device_from_handle((p)->device)->nx_pipeline_cache)
#else
#define NX_PIPELINE_CACHE(p) ((p)->pipelineCache)
#endif
#ifdef __SWITCH__
#include "../../horizon-wine/source/performance_wine.h"
/* thread_profile.c, as upstream e823a778: while a pipeline is compiled, the
 * calling thread may run on any of the application's cores instead of the one
 * it is held to, so a long compilation takes an idle core rather than wait. */
extern unsigned int wine_nx_thread_pipeline_begin(void);
extern void wine_nx_thread_pipeline_end(unsigned int token);
#define NX_VK_PERF_BEGIN(kind) struct nx_perf_token nx_perf = nx_perf_wine_begin(kind); \
    unsigned int nx_affinity = (kind) == NX_PERF_PIPELINE ? wine_nx_thread_pipeline_begin() : 0
#define NX_VK_PIPELINE_DETAILS(is_compute, cache) do { \
    nx_perf.compute = (is_compute); \
    nx_perf.has_cache = !!(cache); \
    nx_perf.compile_required = params->result == VK_PIPELINE_COMPILE_REQUIRED; \
} while (0)
#define NX_VK_PERF_END(kind) do { if ((kind) == NX_PERF_PIPELINE) wine_nx_thread_pipeline_end(nx_affinity); \
    if (nx_perf.tick) wine_nx_perf_end(nx_perf, kind, \
    nx_perf.tid, \
    (uintptr_t)__builtin_return_address(0), params->result); } while (0)
#else
#define NX_VK_PERF_BEGIN(kind)
#define NX_VK_PIPELINE_DETAILS(is_compute, cache)
#define NX_VK_PERF_END(kind)
#endif

/* Mark the first call and its return, even if a driver call never completes. */
#ifdef __SWITCH2__
extern int wine_nx_vk_boot_trace_enabled(void);
extern void wine_nx_vk_boot_trace(const char *operation, const int *result);

#define NX_VK_BOOT_BEGIN(operation) static unsigned int nx_boot_seen; \
    int nx_boot_trace = !__atomic_load_n(&nx_boot_seen, __ATOMIC_RELAXED) && \
                        wine_nx_vk_boot_trace_enabled() && \
                        !__atomic_exchange_n(&nx_boot_seen, 1, __ATOMIC_RELAXED); \
    if (nx_boot_trace) wine_nx_vk_boot_trace(#operation, NULL)
#define NX_VK_BOOT_END(operation, result) do { \
    if (nx_boot_trace) { \
        const int nx_boot_result = (result); \
        wine_nx_vk_boot_trace(#operation, &nx_boot_result); \
    } \
} while (0)
#else
#define NX_VK_BOOT_BEGIN(operation)
#define NX_VK_BOOT_END(operation, result)
#endif

#ifdef __SWITCH2__
#include "../../horizon-wine/source/diagnostics/gpu_trace.h"
extern void wine_nx_vk_checkpoint(const char *, unsigned int, int, int);
#ifdef _WIN64
extern int wine_nx_vk_compile_native(void (*compile)(void *), void *args);
static inline void nx_vk_native_compute(void *args)
{
    struct vkCreateComputePipelines_params *params = args;
    struct vulkan_device *device = vulkan_device_from_handle(params->device);
    params->result = device->p_vkCreateComputePipelines(device->host.device, NX_PIPELINE_CACHE(params),
            params->createInfoCount, params->pCreateInfos, NULL, params->pPipelines);
}
static inline void nx_vk_native_graphics(void *args)
{
    struct vkCreateGraphicsPipelines_params *params = args;
    struct vulkan_device *device = vulkan_device_from_handle(params->device);
    if (wine_nx_vk_boot_trace_enabled()) wine_nx_vk_checkpoint("nativeGraphics", 0, 0, 0);
    params->result = device->p_vkCreateGraphicsPipelines(device->host.device, NX_PIPELINE_CACHE(params),
            params->createInfoCount, params->pCreateInfos, NULL, params->pPipelines);
    if (wine_nx_vk_boot_trace_enabled()) wine_nx_vk_checkpoint("nativeGraphics", 0, 1, params->result);
}
#endif
static inline int nx_vk_checkpoint_needed(enum nx_gpu_op op, unsigned int serial)
{
    switch (op)
    {
    case NX_GPU_vkCreateShaderModule: return serial <= 12;
    case NX_GPU_vkCreateGraphicsPipelines: return serial <= 12;
    case NX_GPU_vkCreateComputePipelines: return serial <= 8;
    case NX_GPU_vkQueueSubmit:
    case NX_GPU_vkQueueSubmit2:
    case NX_GPU_vkQueueSubmit2KHR: return serial <= 2;
    default: return 0;
    }
}
extern void wine_nx_vk_pipeline_info(unsigned int, unsigned int, unsigned long long, unsigned int,
                                     unsigned int, unsigned int, unsigned int, unsigned int, unsigned int);
static inline void nx_vk_pipeline_info(unsigned int serial, unsigned int count,
                                       const VkGraphicsPipelineCreateInfo *info)
{
    const VkBaseInStructure *node;
    unsigned long long flags;
    unsigned int i, stages = 0, parts = 0, links = 0, colors = 0, depth = 0, rendering = 0;
    if (!count || !info) return;
    flags = info->flags;
    for (i = 0; i < info->stageCount; ++i) stages |= info->pStages[i].stage;
    for (node = info->pNext; node; node = node->pNext)
    {
        switch (node->sType)
        {
        case VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT:
            parts = ((const VkGraphicsPipelineLibraryCreateInfoEXT *)node)->flags;
            break;
        case VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR:
            links = ((const VkPipelineLibraryCreateInfoKHR *)node)->libraryCount;
            break;
        case VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO:
            flags = ((const VkPipelineCreateFlags2CreateInfo *)node)->flags;
            break;
        case VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO:
            rendering = 1;
            colors = ((const VkPipelineRenderingCreateInfo *)node)->colorAttachmentCount;
            depth = ((const VkPipelineRenderingCreateInfo *)node)->depthAttachmentFormat;
            break;
        default: break;
        }
    }
    wine_nx_vk_pipeline_info(serial, count, flags, stages, parts, links, colors, depth, rendering);
}
#define NX_GPU_GRAPHICS_INFO(count, info) do { if (nx_checkpoint) nx_vk_pipeline_info(nx_serial, count, info); } while (0)
/* Count operations throughout gameplay. Only boot checkpoints need serial numbers. */
#define NX_GPU_BEGIN(op, detail) static unsigned int nx_calls; \
    int nx_verbose = wine_nx_vk_boot_trace_enabled(); \
    unsigned long long nx_tick = nx_gpu_begin(NX_GPU_##op, detail); \
    unsigned int nx_serial = (nx_verbose && nx_tick) ? __atomic_add_fetch(&nx_calls, 1, __ATOMIC_RELAXED) : 0; \
    int nx_checkpoint = nx_verbose && nx_tick && nx_vk_checkpoint_needed(NX_GPU_##op, nx_serial); \
    if (nx_checkpoint) wine_nx_vk_checkpoint(#op, nx_serial, 0, 0)
#define NX_GPU_END(op, result) do { \
    if (nx_tick) nx_gpu_end(NX_GPU_##op, nx_tick, result); \
    if (nx_checkpoint) wine_nx_vk_checkpoint(#op, nx_serial, 1, result); \
} while (0)
#define NX_GPU_COMPLETE(op) do { if (nx_tick) nx_gpu_complete(NX_GPU_##op); } while (0)
/* Only a successful wait for all entries proves all of their values. */
#define NX_GPU_WAITED(info, result) do { \
    if (nx_tick && (result) == VK_SUCCESS && !((info).flags & VK_SEMAPHORE_WAIT_ANY_BIT)) \
        for (unsigned int i = 0; i < (info).semaphoreCount; ++i) \
            nx_gpu_timeline_wait((uintptr_t)(info).pSemaphores[i], (info).pValues[i]); \
} while (0)
#else
#define NX_GPU_WAITED(info, result)
#define NX_GPU_COMPLETE(op)
#define NX_GPU_GRAPHICS_INFO(count, info)
#define NX_GPU_BEGIN(op, detail)
#define NX_GPU_END(op, result)
#endif
