/* Host fixture with Vulkan headers and a mock native dispatch table. */
#include <assert.h>
#include <vulkan/vulkan_core.h>
struct vulkan_device {
    struct { VkDevice device; } host;
    PFN_vkCreateDescriptorUpdateTemplate p_vkCreateDescriptorUpdateTemplate;
    PFN_vkDestroyDescriptorUpdateTemplate p_vkDestroyDescriptorUpdateTemplate;
    PFN_vkUpdateDescriptorSetWithTemplate p_vkUpdateDescriptorSetWithTemplate;
};
static struct vulkan_device driver;
static struct vulkan_device *vulkan_device_from_handle(VkDevice device) { return &driver; }
#include "../source/vk_descriptor_batch.h"
static unsigned creates,destroys,updates,fail;
static size_t offset;
static VkResult create(VkDevice d,const VkDescriptorUpdateTemplateCreateInfo *ci,
                       const VkAllocationCallbacks *a,VkDescriptorUpdateTemplate *out)
{
    assert(ci->descriptorUpdateEntryCount==2);
    assert(ci->pDescriptorUpdateEntries[1].dstBinding==3);
    offset=ci->pDescriptorUpdateEntries[1].offset;
    if (fail) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out=(VkDescriptorUpdateTemplate)(uintptr_t)++creates;
    return VK_SUCCESS;
}
static void destroy(VkDevice d,VkDescriptorUpdateTemplate t,const VkAllocationCallbacks *a) { destroys++; }
static void update(VkDevice d,VkDescriptorSet s,VkDescriptorUpdateTemplate t,const void *data)
{
    assert(((const VkDescriptorBufferInfo *)data)->range==123);
    assert(((const VkDescriptorImageInfo *)((const char *)data+offset))->imageLayout==VK_IMAGE_LAYOUT_GENERAL);
    updates++;
}
int main(void)
{
    driver=(struct vulkan_device){{0},create,destroy,update};
    VkDevice d=(VkDevice)1;
    VkDescriptorSet set=(VkDescriptorSet)2;
    VkDescriptorSetLayout layout=(VkDescriptorSetLayout)3;
    VkDescriptorSetAllocateInfo alloc={.descriptorSetCount=1,.pSetLayouts=&layout};
    VkDescriptorBufferInfo b={.range=123};
    VkDescriptorImageInfo im={.imageLayout=VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[]={
        {.dstSet=set,.descriptorCount=1,.descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,.pBufferInfo=&b},
        {.dstSet=set,.descriptorCount=1,.dstBinding=3,.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,.pImageInfo=&im}};
    assert(!nx_batch_sets(d,2,w));
    nx_record_sets(d,&alloc,&set);
    assert(nx_batch_sets(d,2,w) && nx_batch_sets(d,2,w));
    assert(creates==1 && updates==2);
    w[1].dstSet=(VkDescriptorSet)4;
    assert(!nx_batch_sets(d,2,w));
    w[1].dstSet=set;
    w[1].pNext=w;
    assert(!nx_batch_sets(d,2,w));
    w[1].pNext=NULL;
    layout=(VkDescriptorSetLayout)5;
    nx_record_sets(d,&alloc,&set);
    fail=1;
    assert(!nx_batch_sets(d,2,w));
    fail=0;
    assert(nx_batch_sets(d,2,w) && creates==2);
    nx_drop_patterns(d,layout);
    assert(destroys==1 && !nx_batch_sets(d,2,w));
    nx_drop_patterns(d,0);
    assert(destroys==2);
}
