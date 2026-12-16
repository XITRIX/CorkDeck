#pragma once
#define NX_GPU_OPS(X) \
    X(vkAllocateMemory) \
    X(vkMapMemory) \
    X(vkMapMemory2) \
    X(vkMapMemory2KHR) \
    X(vkCreateBuffer) \
    X(vkCreateImage) \
    X(vkCreateShaderModule) \
    X(vkCreatePipelineCache) \
    X(vkCreateGraphicsPipelines) \
    X(vkCreateComputePipelines) \
    X(vkQueueSubmit) \
    X(vkQueueSubmit2) \
    X(vkQueueSubmit2KHR) \
    X(vkQueuePresentKHR) \
    X(vkWaitForFences) \
    X(vkWaitSemaphores) \
    X(vkWaitSemaphoresKHR) \
    X(vkQueueWaitIdle) \
    X(vkDeviceWaitIdle) \
    X(vkEndCommandBuffer) \
    X(vkBindImageMemory) \
    X(vkBindBufferMemory) \
    X(vkBindImageMemory2) \
    X(vkBindBufferMemory2) \
    X(vkBindImageMemory2KHR) \
    X(vkBindBufferMemory2KHR) \
    X(vkAcquireNextImageKHR) \
    X(vkAcquireNextImage2KHR)
#define NX_GPU_ENUM(op) NX_GPU_##op,
enum nx_gpu_op { NX_GPU_OPS(NX_GPU_ENUM) NX_GPU_COUNT };
#undef NX_GPU_ENUM
unsigned long long nx_gpu_begin(enum nx_gpu_op op, unsigned long long detail);
void nx_gpu_end(enum nx_gpu_op op, unsigned long long tick, int result);
void nx_gpu_complete(enum nx_gpu_op op);
int nx_gpu_detail_active(void);
void nx_gpu_timeline_create(unsigned long long semaphore);
void nx_gpu_timeline_destroy(unsigned long long semaphore);
void nx_gpu_timeline_submit(unsigned long long semaphore, unsigned long long value, unsigned family);
void nx_gpu_timeline_wait(unsigned long long semaphore, unsigned long long value);
