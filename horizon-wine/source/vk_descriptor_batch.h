/* Included in the Switch 2 Wine Vulkan 64-bit thunks. NVK finishes the
 * descriptor writer once per template, versus once per ordinary write. */
#pragma once
#include <pthread.h>
#include <string.h>
#define NX_BINDINGS 32
#define NX_SETS 16384
#define NX_TEMPLATES 512
struct nx_set_record {
    VkDevice device;
    VkDescriptorSet set;
    VkDescriptorSetLayout layout;
};
struct nx_pattern {
    VkDevice device;
    VkDescriptorSetLayout layout;
    VkDescriptorUpdateTemplate handle;
    unsigned count;
    struct nx_binding { uint32_t binding, type; } keys[NX_BINDINGS];
};
static struct nx_set_record nx_sets[NX_SETS];
static struct nx_pattern nx_patterns[NX_TEMPLATES];
static pthread_mutex_t nx_desc_lock=PTHREAD_MUTEX_INITIALIZER;
unsigned long long nx_desc_batches, nx_desc_writes, nx_desc_fallbacks, nx_desc_created;
static struct nx_set_record *nx_slot(VkDescriptorSet set)
{
    return &nx_sets[(((uint64_t)set>>4)*2654435761u >> 18) & (NX_SETS-1)];
}

/* Non-owning records. A freed or reset set cannot be updated until a new
 * successful allocation, which always replaces its slot, even on collision. */
static void nx_record_sets(VkDevice device, const VkDescriptorSetAllocateInfo *info,
                           const VkDescriptorSet *sets)
{
    pthread_mutex_lock(&nx_desc_lock);
    for (unsigned i=0;i<info->descriptorSetCount;i++)
        *nx_slot(sets[i])=(struct nx_set_record){device,sets[i],info->pSetLayouts[i]};
    pthread_mutex_unlock(&nx_desc_lock);
}

static void nx_drop_patterns(VkDevice device,VkDescriptorSetLayout layout)
{
    struct vulkan_device *d=vulkan_device_from_handle(device);
    pthread_mutex_lock(&nx_desc_lock);
    for (unsigned i=0;i<NX_SETS;i++)
        if (nx_sets[i].device==device && (!layout || nx_sets[i].layout==layout))
            nx_sets[i].device=0;
    for (unsigned i=0;i<NX_TEMPLATES;i++) {
        struct nx_pattern *p=&nx_patterns[i];
        if (p->device==device && (!layout || p->layout==layout)) {
            d->p_vkDestroyDescriptorUpdateTemplate(d->host.device,p->handle,NULL);
            p->device=0;
        }
    }
    pthread_mutex_unlock(&nx_desc_lock);
}

union nx_descriptor {
    VkDescriptorImageInfo image;
    VkDescriptorBufferInfo buffer;
    VkBufferView view;
};
static int nx_batch_sets(VkDevice device,unsigned count,const VkWriteDescriptorSet *w)
{
    struct vulkan_device *d=vulkan_device_from_handle(device);
    struct nx_binding keys[NX_BINDINGS];
    union nx_descriptor data[NX_BINDINGS];
    if (count<2 || count>NX_BINDINGS || !d->p_vkCreateDescriptorUpdateTemplate ||
        !d->p_vkDestroyDescriptorUpdateTemplate || !d->p_vkUpdateDescriptorSetWithTemplate) return 0;
    for (unsigned i=0;i<count;i++) {
        if (w[i].pNext || w[i].dstSet!=w->dstSet || w[i].descriptorCount!=1 ||
            w[i].dstArrayElement || (i && w[i].dstBinding<=w[i-1].dstBinding)) return 0;
        keys[i]=(struct nx_binding){w[i].dstBinding,w[i].descriptorType};
        switch (w[i].descriptorType) {
        case VK_DESCRIPTOR_TYPE_SAMPLER:
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
        case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
            if (!w[i].pImageInfo) return 0;
            memcpy(&data[i].image,w[i].pImageInfo,sizeof(data[i].image));
            break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
            if (!w[i].pBufferInfo) return 0;
            data[i].buffer=*w[i].pBufferInfo;
            break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
            if (!w[i].pTexelBufferView) return 0;
            data[i].view=*w[i].pTexelBufferView;
            break;
        default: return 0;
        }
    }
    if (pthread_mutex_trylock(&nx_desc_lock)) return 0;
    struct nx_set_record set=*nx_slot(w->dstSet);
    if (set.device!=device || set.set!=w->dstSet || !set.layout) goto fallback;
    unsigned hash=((uint64_t)set.layout>>4) ^ (count*2654435761u);
    struct nx_pattern *p=NULL;
    for (unsigned j=0;j<8;j++) {
        struct nx_pattern *q=&nx_patterns[(hash+j)%NX_TEMPLATES];
        if (!q->device) { if (!p) p=q; continue; }
        if (q->device==device && q->layout==set.layout && q->count==count &&
            !memcmp(q->keys,keys,count*sizeof(*keys))) { p=q; break; }
    }
    if (!p) goto fallback;
    if (!p->device) {
        VkDescriptorUpdateTemplateEntry entries[NX_BINDINGS];
        for (unsigned i=0;i<count;i++)
            entries[i]=(VkDescriptorUpdateTemplateEntry){keys[i].binding,0,1,keys[i].type,
                                                        i*sizeof(*data),sizeof(*data)};
        VkDescriptorUpdateTemplateCreateInfo ci={
            .sType=VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO,
            .descriptorUpdateEntryCount=count,.pDescriptorUpdateEntries=entries,
            .templateType=VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET,
            .descriptorSetLayout=set.layout};
        if (d->p_vkCreateDescriptorUpdateTemplate(d->host.device,&ci,NULL,&p->handle)!=VK_SUCCESS)
            goto fallback;
        p->device=device;
        p->layout=set.layout;
        p->count=count;
        memcpy(p->keys,keys,count*sizeof(*keys));
        __atomic_add_fetch(&nx_desc_created,1,__ATOMIC_RELAXED);
    }
    d->p_vkUpdateDescriptorSetWithTemplate(d->host.device,w->dstSet,p->handle,data);
    __atomic_add_fetch(&nx_desc_batches,1,__ATOMIC_RELAXED);
    __atomic_add_fetch(&nx_desc_writes,count,__ATOMIC_RELAXED);
    pthread_mutex_unlock(&nx_desc_lock);
    return 1;
fallback:
    pthread_mutex_unlock(&nx_desc_lock);
    return 0;
}
