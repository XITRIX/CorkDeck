"""Simulate the Switch 2 display handoff, failed setup and pad polling gaps."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
vk = (root / 'dlls/win32u/vulkan.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()

def section(source, first, last):
    start = source.index(first)
    return source[start:source.index(last, start)]

fixture = r'''
#include <assert.h>
#include <stdlib.h>
#include <vulkan/vulkan_core.h>
#define __SWITCH__ 1
#define __SWITCH2__ 1
#define WINE_NX_VULKAN 1
#define FALSE 0
#define TRUE 1
#define max(a,b) ((a) > (b) ? (a) : (b))
#define ERR(...) ((void)0)
#define WARN(...) ((void)0)
#define TRACE(...) ((void)0)
#define FIXME(...) ((void)0)
#define nx_vk_trace(...) ((void)0)
#define nx_vk_device_event(...) ((void)0)
#define NtUserIsWindow(w) 1
#define get_surface_rect(...) 0
#define extents_equals(...) 1
#define surface_get_fshack_dpi(s) 0
#define find_next_struct(...) NULL
#define nx_present_mode VK_PRESENT_MODE_FIFO_KHR
#define nx_upscaling_mode 0
typedef int BOOL, RECT;
struct surface { struct {struct { VkSurfaceKHR surface; } host;} obj; };
struct fs_hack_image { VkCommandBuffer cmd; VkImage user_image,swapchain_image; };
struct swapchain {
    struct fs_hack_image *fs_hack_images;
    VkCommandPool *cmd_pools;
    uint32_t cmd_pool_count;
    struct { int obj; struct { VkSwapchainKHR swapchain; } host, client; } obj;
    struct surface *surface;
    VkExtent2D nx_extent, extents, host_extents;
    int nx_format, nx_osk_usable, nx_present_mode, fshack_dpi, fsr, copy_only;
};
static struct swapchain *published;
static struct surface window;
#define surface_from_handle(x) (&window)
#define swapchain_from_handle(x) NULL
#define vulkan_object_init(o,h) ((void)0)
#define p_insert_object(a,b) insert(a,swapchain)
struct vulkan_instance {
    struct { int has_VK_EXT_surface_maintenance1; } extensions;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR p_vkGetPhysicalDeviceSurfacePresentModesKHR;
    void (*insert)(struct vulkan_instance *, struct swapchain *);
};
struct vulkan_physical_device {
    struct vulkan_instance *instance;
    struct { VkPhysicalDevice physical_device; } host;
    struct { int has_VK_KHR_swapchain_maintenance1; } extensions;
};
struct vulkan_device {
    unsigned queue_count;
    struct { VkDeviceQueueCreateInfo info; } queues[1];
    struct vulkan_physical_device *physical_device;
    struct { VkDevice device; } host;
    PFN_vkBeginCommandBuffer p_vkBeginCommandBuffer;
    PFN_vkEndCommandBuffer p_vkEndCommandBuffer;
    PFN_vkCmdCopyImage p_vkCmdCopyImage;
    PFN_vkCmdPipelineBarrier p_vkCmdPipelineBarrier;
    PFN_vkCreateSwapchainKHR p_vkCreateSwapchainKHR;
    PFN_vkDestroySwapchainKHR p_vkDestroySwapchainKHR;
};
#define vulkan_device_from_handle(d) ((struct vulkan_device *)(d))
static int fail, owns, host_live, allocated, releases;
static VkExtent2D previous;
static unsigned usage;
static VkSwapchainCreateInfoKHR seen;
static int wine_nx_vk_swapchain_acquire(void) { assert(!owns); owns = fail != 1; return owns; }
static void wine_nx_vk_swapchain_release(void) { assert(owns && !host_live); owns = 0; releases++; }
static VkResult caps(VkPhysicalDevice p,VkSurfaceKHR s,VkSurfaceCapabilitiesKHR *c) {
    *c = (VkSurfaceCapabilitiesKHR){0};
    c->currentExtent = owns ? (VkExtent2D){1280,720} : previous;
    c->minImageExtent = c->currentExtent;
    c->supportedUsageFlags = usage;
    return (owns ? fail==2 : fail==6) ? VK_ERROR_SURFACE_LOST_KHR : VK_SUCCESS;
}
static VkResult create(VkDevice d,const VkSwapchainCreateInfoKHR *info,const VkAllocationCallbacks *a,VkSwapchainKHR *out) {
    assert(owns && !host_live);
    seen = *info;
    if (fail == 3) return VK_ERROR_DEVICE_LOST;
    host_live = 1;
    *out = (VkSwapchainKHR)1;
    return VK_SUCCESS;
}
static void destroy(VkDevice d,VkSwapchainKHR s,const VkAllocationCallbacks *a) {
    assert(host_live && !allocated);
    host_live = 0;
}
static void publish(struct vulkan_instance *i,struct swapchain *s) { assert(!fail); published = s; }
static int fail_alloc, attempts;
static void *allocate(size_t n, size_t size) {
    return ++attempts == fail_alloc ? NULL : calloc(n,size);
}
#define malloc(n) allocate(1,n)
#define calloc(n,s) allocate(n,s)
static VkResult init_fs_hack_images(struct vulkan_device *device,struct swapchain *swapchain,
                                   const VkSwapchainCreateInfoKHR *g) {
    uint32_t count=3, i;
    VkResult res=VK_SUCCESS;
    VkImage *real_images;
    allocated=1;
    attempts=0;
''' + section(vk, '    real_images = malloc( count * sizeof(VkImage) );',
              '    if ((res = device->p_vkGetSwapchainImagesKHR(') + r'''
    assert(swapchain->cmd_pool_count==4);
    swapchain->cmd_pools[3]=VK_NULL_HANDLE;
fail:
    free(real_images);
    return res;
}
#undef malloc
#undef calloc
static VkResult init_blit_images(struct vulkan_device *d, struct swapchain *s) {
    assert(!s->copy_only);
    return fail == 5 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}
static void destroy_fs_hack_images(struct vulkan_device *d,struct swapchain *s) {
    free(s->cmd_pools);
    free(s->fs_hack_images);
    allocated=0;
}
#ifdef __SWITCH__
''' + section(vk, 'static BOOL nx_scaled_host_extent(', 'static BOOL swapchain_fshack_changed(') + section(
    vk, 'static VkResult win32u_vkCreateSwapchainKHR(', 'void win32u_vkDestroySwapchainKHR(') + r'''
static int step, cmd_failure;
static VkResult begin(VkCommandBuffer cmd,const VkCommandBufferBeginInfo *begin) {
    assert(step++==0 && begin->flags==VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
    return cmd_failure==1 ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
}
static void barrier(VkCommandBuffer cmd,VkPipelineStageFlags src,VkPipelineStageFlags dst,
        VkDependencyFlags flags,uint32_t m,const VkMemoryBarrier *mem,uint32_t b,
        const VkBufferMemoryBarrier *buf,uint32_t count,const VkImageMemoryBarrier *images) {
    assert(count==2 && images[0].image==(VkImage)1 && images[1].image==(VkImage)2);
    for (int i=0;i<2;++i) {
        assert(images[i].subresourceRange.layerCount==1 && images[i].subresourceRange.levelCount==1);
        assert(images[i].srcQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED);
        assert(images[i].dstQueueFamilyIndex==VK_QUEUE_FAMILY_IGNORED);
    }
    if (step==1) {
        assert(dst==VK_PIPELINE_STAGE_TRANSFER_BIT);
        assert(images[0].oldLayout==VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        assert(images[1].oldLayout==VK_IMAGE_LAYOUT_UNDEFINED);
        assert(images[0].dstAccessMask==VK_ACCESS_TRANSFER_READ_BIT);
        assert(images[1].dstAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT);
    } else {
        assert(step==3 && src==VK_PIPELINE_STAGE_TRANSFER_BIT);
        assert(images[0].newLayout==VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        assert(images[1].newLayout==VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        assert(images[0].srcAccessMask==VK_ACCESS_TRANSFER_READ_BIT);
        assert(images[1].srcAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    ++step;
}
static void copy(VkCommandBuffer cmd,VkImage from,VkImageLayout src,VkImage to,VkImageLayout dst,
                 uint32_t count,const VkImageCopy *region) {
    assert(step++==2 && from==(VkImage)1 && to==(VkImage)2 && count==1);
    assert(src==VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && dst==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    assert(region->extent.width==1280 && region->extent.height==720 && region->extent.depth==1);
    assert(region->srcSubresource.layerCount==1 && region->dstSubresource.layerCount==1);
}
static VkResult end(VkCommandBuffer cmd) {
    assert(step++==4);
    return cmd_failure==2 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}
''' + section(vk, 'static VkResult record_copy_cmd(', '#endif') + r'''
typedef uint64_t u64;
typedef struct { int x,y; } HidAnalogStickState;
typedef struct { int connected, buttons; HidAnalogStickState stick[2]; } PadState;
#define armTicksToNs(t) (t)
#define padGetStickPos(p,i) ((p)->stick[i])
#define padGetButtons(p) ((p)->buttons)
#define padIsConnected(p) ((p)->connected)
static u64 gap_ms;
#define nx_native_worker(t,s,v) (gap_ms = (v))
''' + section(runtime, 'struct pad_observation {', '/* Sample without taking') + r'''
int main(void) {
    struct vulkan_instance inst = {.p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR=caps, .insert=publish};
    struct vulkan_physical_device phys = {.instance=&inst};
    struct vulkan_device dev = {.physical_device=&phys, .p_vkCreateSwapchainKHR=create, .p_vkDestroySwapchainKHR=destroy};
    dev.p_vkBeginCommandBuffer=begin;
    dev.p_vkCmdCopyImage=copy;
    dev.p_vkCmdPipelineBarrier=barrier;
    dev.p_vkEndCommandBuffer=end;
    dev.queue_count=1;
    dev.queues[0].info.queueFamilyIndex=3;
    VkSwapchainCreateInfoKHR g = {.imageExtent={1280,720}, .imageArrayLayers=1, .imageFormat=VK_FORMAT_R8G8B8A8_UNORM, .imageUsage=0x12};
    VkSwapchainKHR out;
    for (int i=0; i<12; ++i) {
        int separate = (i>=1 && i<=6) || i==10;
        int transfer = i==5 || i==6;
        previous = transfer || i>=9 ? (VkExtent2D){1920,1080} : g.imageExtent;
        if (i==7) previous=(VkExtent2D){UINT32_MAX,UINT32_MAX};
        if (i==8) previous=(VkExtent2D){0,0};
        usage = i==6 || i==9 ? 0x12 : i==11 ? 0x10 : 0x1a;
        VkSwapchainCreateInfoKHR test = g;
        if (i==1) test.imageExtent = (VkExtent2D){800,600};
        if (i==9) test.imageArrayLayers=2;
        if (i==11) test.imageUsage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (i==2 || i==10) test.imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
        if (i==3) test.flags = VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
        if (i==4) test.imageUsage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        assert(!win32u_vkCreateSwapchainKHR((VkDevice)&dev,&test,NULL,&out));
        assert(published && allocated==separate && published->fshack_dpi==separate);
        assert(seen.imageExtent.width==1280 && seen.imageExtent.height==720);
        assert(published->copy_only==transfer);
        assert(seen.imageUsage==(transfer ? 2 : separate ? 0xa : test.imageUsage) && seen.imageFormat==g.imageFormat);
        if (transfer) {
            assert(!published->fsr && !(seen.imageUsage & ~usage));
            struct fs_hack_image h = {.user_image=(VkImage)1, .swapchain_image=(VkImage)2};
            VkResult errors[] = {VK_SUCCESS,VK_ERROR_OUT_OF_HOST_MEMORY,VK_ERROR_DEVICE_LOST};
            for (cmd_failure=0;cmd_failure<3;++cmd_failure) {
                step=0;
                assert(record_copy_cmd(&dev,published,&h)==errors[cmd_failure]);
                assert(step==(cmd_failure==1 ? 1 : 5));
            }
        }
        destroy_fs_hack_images(&dev,published); destroy(NULL,NULL,NULL); wine_nx_vk_swapchain_release();
        free(published); published=NULL;
    }
    VkResult expected[] = {0,VK_ERROR_NATIVE_WINDOW_IN_USE_KHR,VK_ERROR_SURFACE_LOST_KHR,
        VK_ERROR_DEVICE_LOST,VK_ERROR_OUT_OF_HOST_MEMORY,VK_ERROR_OUT_OF_DEVICE_MEMORY,VK_ERROR_SURFACE_LOST_KHR};
    usage=0x1a;
    g.imageExtent.width=800;
    for (fail=1; fail<=6; ++fail) {
        fail_alloc=(fail==4);
        releases=0;
        assert(win32u_vkCreateSwapchainKHR((VkDevice)&dev,&g,NULL,&out)==expected[fail]);
        assert(!owns && !host_live && !allocated && !published && releases==(fail!=1 && fail!=6));
    }
    for (fail_alloc=2;fail_alloc<=3;++fail_alloc) {
        releases=0;
        assert(win32u_vkCreateSwapchainKHR((VkDevice)&dev,&g,NULL,&out)==VK_ERROR_OUT_OF_HOST_MEMORY);
        assert(!owns && !host_live && !allocated && !published && releases==1);
    }
    struct pad_observation obs={0};
    PadState pad={.connected=1};
    assert(!observe_pad(&obs,&pad,1));
    assert(observe_pad(&obs,&pad,100000001)==100);
    pad.stick[1].y=-16000;
    assert(!observe_pad(&obs,&pad,200000001));
    pad.stick[1].y=30;
    assert(!observe_pad(&obs,&pad,300000001));
    assert(!observe_pad(&obs,&pad,1230300000001ULL) && gap_ms==1230000);
    assert(observe_pad(&obs,&pad,1230400000001ULL)==100);
    pad.buttons=1;
    assert(!observe_pad(&obs,&pad,1230500000001ULL));
}
'''
sdk = Path(os.environ.get('DEVKITPRO', '/opt/devkitpro')) / 'portlibs/switch2/include'
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'display'
    subprocess.run(['cc','-std=c11','-Wall','-Werror','-Wno-unused-variable',
                    '-fsanitize=address,undefined','-idirafter',str(sdk),
                    '-x','c','-','-o',exe],input=fixture,text=True,check=True)
    subprocess.run([exe],check=True)
