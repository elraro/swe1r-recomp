#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include "d3d_vert_spv.h"
#include "d3d_frag_spv.h"

typedef struct VkTex { VkImage image; VkDeviceMemory memory; VkImageView view; uint32_t w,h; int used; } VkTex;
typedef struct VkVertex { float x,y,z,rhw; uint8_t b,g,r,a; uint8_t sb,sg,sr,sa; float u,v; } VkVertex; /* 32 bytes matches TLVERTEX */

static VkInstance s_instance;
static VkPhysicalDevice s_phys;
static VkDevice s_device;
static VkQueue s_queue;
static uint32_t s_queueFamily;
static VkSurfaceKHR s_surface;
static VkSwapchainKHR s_swapchain;
static VkFormat s_swapFormat = VK_FORMAT_B8G8R8A8_UNORM;
static VkExtent2D s_extent;
static VkImage* s_swapImages;
static uint32_t s_swapImageCount;
static VkCommandPool s_cmdPool;
static VkCommandBuffer s_cmd;
static VkFence s_fence;
static VkImage s_depthImage = VK_NULL_HANDLE;
static VkDeviceMemory s_depthMemory = VK_NULL_HANDLE;
static VkImageView s_depthView = VK_NULL_HANDLE;
static VkFormat s_depthFormat = VK_FORMAT_D16_UNORM;
static VkSemaphore s_imgAvail = VK_NULL_HANDLE;
static VkSemaphore s_renderDone = VK_NULL_HANDLE;

static VkImage s_rtImage; static VkDeviceMemory s_rtMemory; static VkImageView s_rtView;
static VkRenderPass s_renderPass;
static VkFramebuffer s_framebuffer;
static VkPipelineLayout s_pipeLayout;
static VkPipeline s_pipeline; /* blend=1 depth=test+write */
static VkPipeline s_pipelineNoBlend = VK_NULL_HANDLE; /* blend=0 depth=test+write */
static VkPipeline s_pipelineBlendNoDepth = VK_NULL_HANDLE; /* blend=1 depth=0 */
static VkPipeline s_pipelineNoBlendNoDepth = VK_NULL_HANDLE; /* blend=0 depth=0 */
static VkPipeline s_pipelineBlendDepthTest = VK_NULL_HANDLE; /* blend=1 depth=test no write */
static VkPipeline s_pipelineNoBlendDepthTest = VK_NULL_HANDLE; /* blend=0 depth=test no write */
static int s_useBlend = 1;
static int s_depthMode = 2; /* 0=off 1=test 2=test+write; default on (D3D ZENABLE default TRUE) */
void port_vk_set_blend(int enable){ s_useBlend = enable ? 1 : 0; }
void port_vk_set_depth(int test, int write){
    if (!test) s_depthMode = 0;
    else if (write) s_depthMode = 2;
    else s_depthMode = 1;
}
static VkDescriptorSetLayout s_descLayout;
static VkDescriptorPool s_descPool;
static VkSampler s_sampler; /* legacy default */
static VkSampler s_samplers[4]; /* [uClamp|(vClamp<<1)] 0=wrap/wrap 1=clampU 2=clampV 3=clamp/clamp */
extern uint32_t port_ddraw_tss_address_u(void);
extern uint32_t port_ddraw_tss_address_v(void);
static VkSampler pick_sampler(void) {
    uint32_t u = port_ddraw_tss_address_u();
    uint32_t v = port_ddraw_tss_address_v();
    int uc = (u == 3); /* D3DTADDRESS_CLAMP */
    int vc = (v == 3);
    VkSampler samp = s_samplers[uc | (vc<<1)];
    return samp ? samp : s_sampler;
}

static VkBuffer s_vbuf; static VkDeviceMemory s_vmem; static void* s_vmap; static size_t s_vcap; static size_t s_voff;
static VkBuffer s_ibuf; static VkDeviceMemory s_imem; static void* s_imap; static size_t s_icap; static size_t s_ioff;

static VkTex s_textures[4096];
static uint32_t s_whiteTex = 0;
static uint32_t s_boundTex = 0;
static int s_vkOk = 0;
static int s_frameActive = 0;
static int s_rtW=0,s_rtH=0;
static uint32_t s_frameIndex = 0;
static uint32_t s_swapImageIndex = 0;

typedef struct PushPC { float screen[2]; int useTex; int alphaBlend; } PushPC;

static uint32_t find_mem_type(uint32_t typeFilter, VkMemoryPropertyFlags props)
{
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(s_phys, &mp);
    for (uint32_t i=0;i<mp.memoryTypeCount;i++) if ((typeFilter & (1u<<i)) && (mp.memoryTypes[i].propertyFlags & props) == props) return i;
    return 0;
}
static VkCommandBuffer begin_one_shot(void)
{
    VkCommandBufferAllocateInfo ai={VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool=s_cmdPool; ai.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount=1;
    VkCommandBuffer cmd; vkAllocateCommandBuffers(s_device,&ai,&cmd);
    VkCommandBufferBeginInfo bi={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(cmd,&bi);
    return cmd;
}
static void end_one_shot_submit(VkCommandBuffer cmd)
{
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si={VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount=1; si.pCommandBuffers=&cmd;
    vkQueueSubmit(s_queue,1,&si,VK_NULL_HANDLE);
    vkQueueWaitIdle(s_queue);
    vkFreeCommandBuffers(s_device,s_cmdPool,1,&cmd);
}
static void cmd_barrier(VkCommandBuffer cmd, VkImage img, VkImageLayout oldL, VkImageLayout newL, VkAccessFlags srcA, VkAccessFlags dstA, VkPipelineStageFlags srcS, VkPipelineStageFlags dstS)
{
    VkImageMemoryBarrier b={VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout=oldL; b.newLayout=newL; b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED; b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    b.image=img; b.subresourceRange.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; b.subresourceRange.levelCount=1; b.subresourceRange.layerCount=1;
    b.srcAccessMask=srcA; b.dstAccessMask=dstA;
    vkCmdPipelineBarrier(cmd,srcS,dstS,0,0,NULL,0,NULL,1,&b);
}
static int create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props, VkBuffer* buf, VkDeviceMemory* mem, void** map)
{
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size; bci.usage = usage; bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(s_device, &bci, NULL, buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements br; vkGetBufferMemoryRequirements(s_device, *buf, &br);
    VkMemoryAllocateInfo bai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    bai.allocationSize = br.size; bai.memoryTypeIndex = find_mem_type(br.memoryTypeBits, props);
    if (vkAllocateMemory(s_device, &bai, NULL, mem) != VK_SUCCESS) return 0;
    vkBindBufferMemory(s_device, *buf, *mem, 0);
    if (map) vkMapMemory(s_device, *mem, 0, br.size, 0, map);
    return 1;
}
static VkShaderModule make_shader(const unsigned char* code, unsigned int len)
{
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = len; ci.pCode = (const uint32_t*)code;
    VkShaderModule m = VK_NULL_HANDLE; vkCreateShaderModule(s_device, &ci, NULL, &m); return m;
}

static void destroy_texture_slot(uint32_t id)
{
    if (id == 0 || id >= 4096) return;
    VkTex* t = &s_textures[id];
    if (!t->used) return;
    if (t->view) vkDestroyImageView(s_device,t->view,NULL);
    if (t->image) vkDestroyImage(s_device,t->image,NULL);
    if (t->memory) vkFreeMemory(s_device,t->memory,NULL);
    memset(t,0,sizeof(*t));
}

uint32_t port_vk_create_texture_rgba(const void* pixels, int w, int h, int pitchBytes)
{
    if (!s_vkOk || !pixels || w<=0 || h<=0) return 0;
    uint32_t slot = 0;
    for (uint32_t i=1;i<4096;i++) if (!s_textures[i].used) { slot=i; break; }
    if (slot==0) return 0;
    VkTex* t = &s_textures[slot]; memset(t,0,sizeof(*t)); t->w=w; t->h=h; t->used=1;
    VkDeviceSize size = (VkDeviceSize)w*h*4;
    VkBuffer sb; VkDeviceMemory sm; void* map=NULL;
    if (!create_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &sb,&sm,&map)) { t->used=0; return 0; }
    for (int y=0;y<h;y++) memcpy((uint8_t*)map + y*w*4, (const uint8_t*)pixels + y*pitchBytes, (size_t)w*4);
    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D; ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent.width=(uint32_t)w; ici.extent.height=(uint32_t)h; ici.extent.depth=1;
    ici.mipLevels=1; ici.arrayLayers=1; ici.samples=VK_SAMPLE_COUNT_1_BIT;
    ici.tiling=VK_IMAGE_TILING_OPTIMAL; ici.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    if (vkCreateImage(s_device,&ici,NULL,&t->image) != VK_SUCCESS) { vkDestroyBuffer(s_device,sb,NULL); vkFreeMemory(s_device,sm,NULL); t->used=0; return 0; }
    VkMemoryRequirements ir; vkGetImageMemoryRequirements(s_device,t->image,&ir);
    VkMemoryAllocateInfo ai={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize=ir.size; ai.memoryTypeIndex=find_mem_type(ir.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vkAllocateMemory(s_device,&ai,NULL,&t->memory); vkBindImageMemory(s_device,t->image,t->memory,0);
    VkCommandBuffer cmd = begin_one_shot();
    cmd_barrier(cmd,t->image,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,0,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy copy={0}; copy.imageSubresource.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; copy.imageSubresource.layerCount=1; copy.imageExtent.width=(uint32_t)w; copy.imageExtent.height=(uint32_t)h; copy.imageExtent.depth=1;
    vkCmdCopyBufferToImage(cmd,sb,t->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
    cmd_barrier(cmd,t->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    end_one_shot_submit(cmd);
    vkDestroyBuffer(s_device,sb,NULL); vkFreeMemory(s_device,sm,NULL);
    VkImageViewCreateInfo vci={VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image=t->image; vci.viewType=VK_IMAGE_VIEW_TYPE_2D; vci.format=VK_FORMAT_R8G8B8A8_UNORM;
    vci.subresourceRange.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; vci.subresourceRange.levelCount=1; vci.subresourceRange.layerCount=1;
    vkCreateImageView(s_device,&vci,NULL,&t->view);
    return slot;
}

void port_vk_destroy_texture(uint32_t id) { if (s_vkOk) destroy_texture_slot(id); }

static void destroy_rt(void)
{
    if (s_framebuffer) { vkDestroyFramebuffer(s_device,s_framebuffer,NULL); s_framebuffer=VK_NULL_HANDLE; }
    if (s_rtView) { vkDestroyImageView(s_device,s_rtView,NULL); s_rtView=VK_NULL_HANDLE; }
    if (s_rtImage) { vkDestroyImage(s_device,s_rtImage,NULL); s_rtImage=VK_NULL_HANDLE; }
    if (s_rtMemory) { vkFreeMemory(s_device,s_rtMemory,NULL); s_rtMemory=VK_NULL_HANDLE; }
    if (s_depthView) { vkDestroyImageView(s_device,s_depthView,NULL); s_depthView=VK_NULL_HANDLE; }
    if (s_depthImage) { vkDestroyImage(s_device,s_depthImage,NULL); s_depthImage=VK_NULL_HANDLE; }
    if (s_depthMemory) { vkFreeMemory(s_device,s_depthMemory,NULL); s_depthMemory=VK_NULL_HANDLE; }
}

static int ensure_rt(int w,int h)
{
    if (s_rtImage && s_rtW==w && s_rtH==h) return 1;
    vkDeviceWaitIdle(s_device);
    destroy_rt();
    VkImageCreateInfo ici={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType=VK_IMAGE_TYPE_2D; ici.format=VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent.width=(uint32_t)w; ici.extent.height=(uint32_t)h; ici.extent.depth=1;
    ici.mipLevels=1; ici.arrayLayers=1; ici.samples=VK_SAMPLE_COUNT_1_BIT; ici.tiling=VK_IMAGE_TILING_OPTIMAL;
    ici.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(s_device,&ici,NULL,&s_rtImage)!=VK_SUCCESS) return 0;
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(s_device,s_rtImage,&mr);
    VkMemoryAllocateInfo ai={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize=mr.size; ai.memoryTypeIndex=find_mem_type(mr.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vkAllocateMemory(s_device,&ai,NULL,&s_rtMemory); vkBindImageMemory(s_device,s_rtImage,s_rtMemory,0);
    VkImageViewCreateInfo vci={VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vci.image=s_rtImage; vci.viewType=VK_IMAGE_VIEW_TYPE_2D; vci.format=VK_FORMAT_R8G8B8A8_UNORM;
    vci.subresourceRange.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; vci.subresourceRange.levelCount=1; vci.subresourceRange.layerCount=1;
    vkCreateImageView(s_device,&vci,NULL,&s_rtView);

    /* depth */
    VkImageCreateInfo dci={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    dci.imageType=VK_IMAGE_TYPE_2D; dci.format=s_depthFormat;
    dci.extent.width=(uint32_t)w; dci.extent.height=(uint32_t)h; dci.extent.depth=1;
    dci.mipLevels=1; dci.arrayLayers=1; dci.samples=VK_SAMPLE_COUNT_1_BIT; dci.tiling=VK_IMAGE_TILING_OPTIMAL;
    dci.usage=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    dci.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(s_device,&dci,NULL,&s_depthImage)!=VK_SUCCESS) return 0;
    VkMemoryRequirements dmr; vkGetImageMemoryRequirements(s_device,s_depthImage,&dmr);
    VkMemoryAllocateInfo dai={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; dai.allocationSize=dmr.size; dai.memoryTypeIndex=find_mem_type(dmr.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vkAllocateMemory(s_device,&dai,NULL,&s_depthMemory); vkBindImageMemory(s_device,s_depthImage,s_depthMemory,0);
    VkImageViewCreateInfo dvci={VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; dvci.image=s_depthImage; dvci.viewType=VK_IMAGE_VIEW_TYPE_2D; dvci.format=s_depthFormat;
    dvci.subresourceRange.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT; dvci.subresourceRange.levelCount=1; dvci.subresourceRange.layerCount=1;
    vkCreateImageView(s_device,&dvci,NULL,&s_depthView);

    VkImageView atts[2] = { s_rtView, s_depthView };
    VkFramebufferCreateInfo fci={VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fci.renderPass=s_renderPass; fci.attachmentCount=2; fci.pAttachments=atts; fci.width=(uint32_t)w; fci.height=(uint32_t)h; fci.layers=1;
    vkCreateFramebuffer(s_device,&fci,NULL,&s_framebuffer);
    /* transition RT and depth */
    VkCommandBuffer cmd=begin_one_shot();
    cmd_barrier(cmd,s_rtImage,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,0,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    {
        VkImageMemoryBarrier b={VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED; b.newLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED; b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.image=s_depthImage; b.subresourceRange.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT; b.subresourceRange.levelCount=1; b.subresourceRange.layerCount=1;
        b.dstAccessMask=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,0,0,NULL,0,NULL,1,&b);
    }
    end_one_shot_submit(cmd);
    s_rtW=w; s_rtH=h;
    return 1;
}

static VkDescriptorSet make_desc_set_for_texture(uint32_t texId)
{
    if (texId == 0 || texId >= 4096 || !s_textures[texId].used) texId = s_whiteTex;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo dsai={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; dsai.descriptorPool=s_descPool; dsai.descriptorSetCount=1; dsai.pSetLayouts=&s_descLayout;
    if (vkAllocateDescriptorSets(s_device,&dsai,&set) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkDescriptorImageInfo ii={0}; ii.sampler=pick_sampler(); ii.imageView=s_textures[texId].view ? s_textures[texId].view : s_textures[s_whiteTex].view; ii.imageLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet w={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; w.dstSet=set; w.dstBinding=0; w.descriptorCount=1; w.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo=&ii;
    vkUpdateDescriptorSets(s_device,1,&w,0,NULL);
    return set;
}

static int create_pipeline_objects(void)
{
    /* render pass (color + depth) */
    VkAttachmentDescription atts[2]; memset(atts,0,sizeof(atts));
    atts[0].format = VK_FORMAT_R8G8B8A8_UNORM;
    atts[0].samples = VK_SAMPLE_COUNT_1_BIT;
    atts[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    atts[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    atts[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    atts[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    atts[1].format = s_depthFormat;
    atts[1].samples = VK_SAMPLE_COUNT_1_BIT;
    atts[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    atts[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    atts[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    atts[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    atts[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    atts[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference colorRef={0}; colorRef.attachment=0; colorRef.layout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference depthRef={0}; depthRef.attachment=1; depthRef.layout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkSubpassDescription sub={0}; sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS; sub.colorAttachmentCount=1; sub.pColorAttachments=&colorRef; sub.pDepthStencilAttachment=&depthRef;
    VkRenderPassCreateInfo rpci={VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO}; rpci.attachmentCount=2; rpci.pAttachments=atts; rpci.subpassCount=1; rpci.pSubpasses=&sub;
    if (vkCreateRenderPass(s_device,&rpci,NULL,&s_renderPass)!=VK_SUCCESS) return 0;

    /* descriptors */
    for (int i=0;i<4;i++) {
        VkSamplerCreateInfo si={VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter=VK_FILTER_LINEAR; si.minFilter=VK_FILTER_LINEAR;
        si.addressModeU = (i & 1) ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
        si.addressModeV = (i & 2) ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
        si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        si.maxLod=0.0f;
        vkCreateSampler(s_device,&si,NULL,&s_samplers[i]);
    }
    s_sampler = s_samplers[0];

    VkDescriptorSetLayoutBinding bind={0}; bind.binding=0; bind.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; bind.descriptorCount=1; bind.stageFlags=VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo dlci={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; dlci.bindingCount=1; dlci.pBindings=&bind;
    vkCreateDescriptorSetLayout(s_device,&dlci,NULL,&s_descLayout);

    VkPushConstantRange pcr={0}; pcr.stageFlags=VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT; pcr.offset=0; pcr.size=sizeof(PushPC);
    VkPipelineLayoutCreateInfo plci={VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; plci.setLayoutCount=1; plci.pSetLayouts=&s_descLayout; plci.pushConstantRangeCount=1; plci.pPushConstantRanges=&pcr;
    if (vkCreatePipelineLayout(s_device,&plci,NULL,&s_pipeLayout)!=VK_SUCCESS) return 0;

    VkShaderModule vs = make_shader(d3d_vert_spv, d3d_vert_spv_len);
    VkShaderModule fs = make_shader(d3d_frag_spv, d3d_frag_spv_len);
    if (!vs || !fs) return 0;
    VkPipelineShaderStageCreateInfo stages[2];
    memset(stages,0,sizeof(stages));
    stages[0].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT; stages[0].module=vs; stages[0].pName="main";
    stages[1].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module=fs; stages[1].pName="main";

    VkVertexInputBindingDescription bindDesc={0}; bindDesc.binding=0; bindDesc.stride=sizeof(VkVertex); bindDesc.inputRate=VK_VERTEX_INPUT_RATE_VERTEX;
    VkVertexInputAttributeDescription attrs[4];
    memset(attrs,0,sizeof(attrs));
    attrs[0].location=0; attrs[0].binding=0; attrs[0].format=VK_FORMAT_R32G32B32A32_SFLOAT; attrs[0].offset=0; /* x,y,z,rhw */
    attrs[1].location=1; attrs[1].binding=0; attrs[1].format=VK_FORMAT_B8G8R8A8_UNORM; attrs[1].offset=16; /* color */
    attrs[2].location=2; attrs[2].binding=0; attrs[2].format=VK_FORMAT_B8G8R8A8_UNORM; attrs[2].offset=20; /* specular */
    attrs[3].location=3; attrs[3].binding=0; attrs[3].format=VK_FORMAT_R32G32_SFLOAT; attrs[3].offset=24; /* u,v */
    VkPipelineVertexInputStateCreateInfo vi={VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount=1; vi.pVertexBindingDescriptions=&bindDesc; vi.vertexAttributeDescriptionCount=4; vi.pVertexAttributeDescriptions=attrs;

    VkPipelineInputAssemblyStateCreateInfo ia={VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO}; ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vp={VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; vp.viewportCount=1; vp.scissorCount=1;
    VkDynamicState dynStates[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn={VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; dyn.dynamicStateCount=2; dyn.pDynamicStates=dynStates;

    VkPipelineRasterizationStateCreateInfo rs={VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode=VK_POLYGON_MODE_FILL; rs.cullMode=VK_CULL_MODE_NONE; rs.frontFace=VK_FRONT_FACE_CLOCKWISE; rs.lineWidth=1.0f;
    VkPipelineMultisampleStateCreateInfo ms={VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cba={0};
    cba.blendEnable=VK_TRUE;
    cba.srcColorBlendFactor=VK_BLEND_FACTOR_SRC_ALPHA;
    cba.dstColorBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.colorBlendOp=VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor=VK_BLEND_FACTOR_ONE;
    cba.dstAlphaBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.alphaBlendOp=VK_BLEND_OP_ADD;
    cba.colorWriteMask=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb={VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; cb.attachmentCount=1; cb.pAttachments=&cba;

    VkPipelineDepthStencilStateCreateInfo dsWrite={VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dsWrite.depthTestEnable = VK_TRUE; dsWrite.depthWriteEnable = VK_TRUE;
    dsWrite.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    dsWrite.depthBoundsTestEnable = VK_FALSE; dsWrite.stencilTestEnable = VK_FALSE;

    VkGraphicsPipelineCreateInfo gp={VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount=2; gp.pStages=stages; gp.pVertexInputState=&vi; gp.pInputAssemblyState=&ia; gp.pViewportState=&vp;
    gp.pRasterizationState=&rs; gp.pMultisampleState=&ms; gp.pColorBlendState=&cb; gp.pDynamicState=&dyn;
    gp.pDepthStencilState = &dsWrite;
    gp.layout=s_pipeLayout; gp.renderPass=s_renderPass; gp.subpass=0;
    VkResult pr = vkCreateGraphicsPipelines(s_device,VK_NULL_HANDLE,1,&gp,NULL,&s_pipeline);
    /* no-blend variant */
    VkPipelineColorBlendAttachmentState cbaNo = cba;
    cbaNo.blendEnable = VK_FALSE;
    VkPipelineColorBlendStateCreateInfo cbNo = cb; cbNo.pAttachments = &cbaNo;
    gp.pColorBlendState = &cbNo;
    VkResult pr2 = vkCreateGraphicsPipelines(s_device,VK_NULL_HANDLE,1,&gp,NULL,&s_pipelineNoBlend);

    /* depth off variants */
    VkPipelineDepthStencilStateCreateInfo dsOff={VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dsOff.depthTestEnable = VK_FALSE; dsOff.depthWriteEnable = VK_FALSE;
    dsOff.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    gp.pDepthStencilState = &dsOff;
    gp.pColorBlendState = &cb;
    VkResult pr3 = vkCreateGraphicsPipelines(s_device,VK_NULL_HANDLE,1,&gp,NULL,&s_pipelineBlendNoDepth);
    gp.pColorBlendState = &cbNo;
    VkResult pr4 = vkCreateGraphicsPipelines(s_device,VK_NULL_HANDLE,1,&gp,NULL,&s_pipelineNoBlendNoDepth);

    /* depth test, no write */
    VkPipelineDepthStencilStateCreateInfo dsTest={VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dsTest.depthTestEnable = VK_TRUE; dsTest.depthWriteEnable = VK_FALSE;
    dsTest.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    gp.pDepthStencilState = &dsTest;
    gp.pColorBlendState = &cb;
    VkResult pr5 = vkCreateGraphicsPipelines(s_device,VK_NULL_HANDLE,1,&gp,NULL,&s_pipelineBlendDepthTest);
    gp.pColorBlendState = &cbNo;
    VkResult pr6 = vkCreateGraphicsPipelines(s_device,VK_NULL_HANDLE,1,&gp,NULL,&s_pipelineNoBlendDepthTest);

    vkDestroyShaderModule(s_device,vs,NULL); vkDestroyShaderModule(s_device,fs,NULL);
    return pr == VK_SUCCESS && pr2 == VK_SUCCESS && pr3 == VK_SUCCESS && pr4 == VK_SUCCESS && pr5 == VK_SUCCESS && pr6 == VK_SUCCESS;
}

static SDL_Window* s_window_for_surface = NULL;
static int s_swapchainDirty = 0;
static int s_surfaceLost = 0;

/* The swapchain follows the surface: pick a format and alpha mode the surface offers (Android
 * surfaces often have only RGBA8 and INHERIT), leave rotation to the compositor (IDENTITY), and
 * size it to the surface. Images start in PRESENT_SRC like a presented frame. */
static int create_swapchain(SDL_Window* window)
{
    VkSurfaceCapabilitiesKHR caps;
    static int s_failLogs = 0;
    VkResult cr = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s_phys, s_surface, &caps);
    if (cr != VK_SUCCESS) {
        if (s_failLogs++ < 8) fprintf(stderr, "[vk] surface capabilities unavailable (%d)\n", (int)cr);
        s_swapchainDirty = 1;
        if (cr == VK_ERROR_SURFACE_LOST_KHR) s_surfaceLost = 1;
        return 0;
    }
    s_extent = caps.currentExtent;
    if (s_extent.width == UINT32_MAX) {
        int pw = 640, ph = 480;
        if (window) SDL_GetWindowSizeInPixels(window, &pw, &ph);
        s_extent.width = (uint32_t)pw; s_extent.height = (uint32_t)ph;
        if (s_extent.width < caps.minImageExtent.width) s_extent.width = caps.minImageExtent.width;
        if (s_extent.height < caps.minImageExtent.height) s_extent.height = caps.minImageExtent.height;
        if (caps.maxImageExtent.width && s_extent.width > caps.maxImageExtent.width) s_extent.width = caps.maxImageExtent.width;
        if (caps.maxImageExtent.height && s_extent.height > caps.maxImageExtent.height) s_extent.height = caps.maxImageExtent.height;
    }
    if (s_extent.width == 0 || s_extent.height == 0) {
        /* minimized: try again later */
        s_swapchainDirty = 1;
        return 0;
    }

    uint32_t fmtCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(s_phys, s_surface, &fmtCount, NULL);
    VkSurfaceFormatKHR* fmts = (VkSurfaceFormatKHR*)malloc(sizeof(VkSurfaceFormatKHR) * (fmtCount ? fmtCount : 1));
    vkGetPhysicalDeviceSurfaceFormatsKHR(s_phys, s_surface, &fmtCount, fmts);
    VkSurfaceFormatKHR chosen = { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
    int found = 0;
    static const VkFormat preferred[] = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM };
    for (int p = 0; p < 2 && !found; p++)
        for (uint32_t i = 0; i < fmtCount; i++)
            if (fmts[i].format == preferred[p] && fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { chosen = fmts[i]; found = 1; break; }
    if (!found && fmtCount == 1 && fmts[0].format == VK_FORMAT_UNDEFINED) found = 1; /* any format */
    if (!found && fmtCount) chosen = fmts[0];
    free(fmts);
    s_swapFormat = chosen.format;

    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & alpha)) {
        static const VkCompositeAlphaFlagBitsKHR order[] = {
            VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR };
        for (int i = 0; i < 3; i++) if (caps.supportedCompositeAlpha & order[i]) { alpha = order[i]; break; }
    }
    VkSurfaceTransformFlagBitsKHR transform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
        ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;

    VkSwapchainKHR old = s_swapchain;
    VkSwapchainCreateInfoKHR sci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = s_surface; sci.minImageCount = caps.minImageCount + 1; if (caps.maxImageCount && sci.minImageCount > caps.maxImageCount) sci.minImageCount = caps.maxImageCount;
    sci.imageFormat = chosen.format; sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = s_extent; sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE; sci.preTransform = transform;
    sci.compositeAlpha = alpha; sci.presentMode = VK_PRESENT_MODE_FIFO_KHR; sci.clipped = VK_TRUE;
    sci.oldSwapchain = old;
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    VkResult r = vkCreateSwapchainKHR(s_device, &sci, NULL, &sc);
    if (old) vkDestroySwapchainKHR(s_device, old, NULL);
    s_swapchain = VK_NULL_HANDLE;
    free(s_swapImages); s_swapImages = NULL; s_swapImageCount = 0;
    if (r != VK_SUCCESS) {
        if (s_failLogs++ < 8) fprintf(stderr, "[vk] vkCreateSwapchainKHR failed (%d)\n", (int)r);
        s_swapchainDirty = 1;
        /* the surface belongs to a native window Android has replaced: make a new one */
        if (r == VK_ERROR_SURFACE_LOST_KHR || r == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) s_surfaceLost = 1;
        return 0;
    }
    s_failLogs = 0;
    s_swapchain = sc;
    vkGetSwapchainImagesKHR(s_device, s_swapchain, &s_swapImageCount, NULL);
    s_swapImages = (VkImage*)malloc(sizeof(VkImage)*s_swapImageCount);
    vkGetSwapchainImagesKHR(s_device, s_swapchain, &s_swapImageCount, s_swapImages);

    VkCommandBuffer cmd = begin_one_shot();
    for (uint32_t i=0;i<s_swapImageCount;i++) cmd_barrier(cmd, s_swapImages[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0,0, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    end_one_shot_submit(cmd);
    s_swapchainDirty = 0;
    fprintf(stderr, "[vk] swapchain %ux%u format=%d alpha=0x%x transform=0x%x (current 0x%x) images=%u\n",
            s_extent.width, s_extent.height, (int)chosen.format, (unsigned)alpha, (unsigned)transform,
            (unsigned)caps.currentTransform, s_swapImageCount);
    return 1;
}

/* Called when the window changes size or comes back (Android recreates its native window when the
 * app returns from the background, which invalidates the surface). */
void port_vk_window_changed(int surface_lost)
{
    s_swapchainDirty = 1;
    if (surface_lost) s_surfaceLost = 1;
}

/* Brings the swapchain up to date before a frame; 0 when there is nothing to present to yet. */
static int ensure_swapchain(void)
{
    if (!s_swapchainDirty && !s_surfaceLost && s_swapchain) return 1;
    vkDeviceWaitIdle(s_device);
    if (s_surfaceLost) {
        if (s_swapchain) { vkDestroySwapchainKHR(s_device, s_swapchain, NULL); s_swapchain = VK_NULL_HANDLE; }
        if (s_surface) { vkDestroySurfaceKHR(s_instance, s_surface, NULL); s_surface = VK_NULL_HANDLE; }
        if (!SDL_Vulkan_CreateSurface(s_window_for_surface, s_instance, NULL, &s_surface)) {
            fprintf(stderr, "[vk] SDL_Vulkan_CreateSurface (recreate) failed: %s\n", SDL_GetError());
            return 0;
        }
        VkBool32 present = 0;
        vkGetPhysicalDeviceSurfaceSupportKHR(s_phys, s_queueFamily, s_surface, &present);
        if (!present) fprintf(stderr, "[vk] warning: new surface not presentable from queue family %u\n", s_queueFamily);
        s_surfaceLost = 0;
    }
    return create_swapchain(s_window_for_surface);
}

static void handle_present_result(VkResult r)
{
    if (r == VK_ERROR_OUT_OF_DATE_KHR) s_swapchainDirty = 1;
    else if (r == VK_ERROR_SURFACE_LOST_KHR) { s_swapchainDirty = 1; s_surfaceLost = 1; }
    /* VK_SUBOPTIMAL_KHR: Android reports it while the compositor rotates for us; keep going. */
}

/* Where a srcW x srcH frame lands in the swapchain: as large as fits, aspect kept, centered. */
static void letterbox_dst(uint32_t srcW, uint32_t srcH, VkOffset3D* o0, VkOffset3D* o1)
{
    uint32_t dw = s_extent.width, dh = s_extent.height;
    if (srcW && srcH) {
        if ((uint64_t)dw * srcH > (uint64_t)dh * srcW) dw = (uint32_t)((uint64_t)dh * srcW / srcH);
        else dh = (uint32_t)((uint64_t)dw * srcH / srcW);
    }
    o0->x = (int32_t)((s_extent.width - dw) / 2); o0->y = (int32_t)((s_extent.height - dh) / 2); o0->z = 0;
    o1->x = o0->x + (int32_t)dw; o1->y = o0->y + (int32_t)dh; o1->z = 1;
}

/* The same rectangle for input: maps a position in the window (pixels) to the game's frame.
 * Returns 0 when the point is outside the picture. */
int port_vk_window_to_frame(float wx, float wy, int frameW, int frameH, float* fx, float* fy)
{
    if (!s_vkOk || frameW <= 0 || frameH <= 0 || !s_extent.width || !s_extent.height) {
        *fx = wx; *fy = wy;
        return 1;
    }
    VkOffset3D o0, o1;
    letterbox_dst((uint32_t)frameW, (uint32_t)frameH, &o0, &o1);
    *fx = (wx - (float)o0.x) * (float)frameW / (float)(o1.x - o0.x);
    *fy = (wy - (float)o0.y) * (float)frameH / (float)(o1.y - o0.y);
    if (*fx < 0) *fx = 0;
    if (*fy < 0) *fy = 0;
    if (*fx > frameW - 1) *fx = (float)(frameW - 1);
    if (*fy > frameH - 1) *fy = (float)(frameH - 1);
    return wx >= o0.x && wx < o1.x && wy >= o0.y && wy < o1.y;
}

/* Black bars around the letterboxed frame. */
static void clear_swap_image(VkCommandBuffer cmd, VkImage img)
{
    VkClearColorValue black = {{0.0f, 0.0f, 0.0f, 1.0f}};
    VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
    VkImageMemoryBarrier b={VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED; b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    b.image=img; b.subresourceRange=range;
    b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,NULL,0,NULL,1,&b);
}

/* ---- overlay sprites (touch controls, src/Port/port_input.c) ----
 * Opaque RGBA images blitted onto the swapchain image after the game's frame, mostly into the
 * letterbox bars. Each slot is one image kept in TRANSFER_SRC layout. */
#define PORT_VK_OVERLAY_SLOTS 32
#define PORT_VK_OVERLAY_DRAWS 64
typedef struct { VkImage img; VkDeviceMemory mem; int w, h; } OvSprite;
typedef struct { int slot, x, y; } OvDraw;
static OvSprite s_ov[PORT_VK_OVERLAY_SLOTS];
static OvDraw s_ovDraws[PORT_VK_OVERLAY_DRAWS];
static int s_ovDrawCount = 0;

/* port_input.c: lays out and queues the overlay for this frame (frame rect in swapchain pixels). */
extern void Port_Input_DrawOverlay(int extW, int extH, int fx0, int fy0, int fx1, int fy1);

static void overlay_destroy_slot(int slot)
{
    OvSprite* o = &s_ov[slot];
    if (o->img) vkDestroyImage(s_device, o->img, NULL);
    if (o->mem) vkFreeMemory(s_device, o->mem, NULL);
    memset(o, 0, sizeof(*o));
}

int port_vk_overlay_upload(int slot, const void* rgba, int w, int h)
{
    if (!s_vkOk || slot < 0 || slot >= PORT_VK_OVERLAY_SLOTS || w <= 0 || h <= 0) return 0;
    vkDeviceWaitIdle(s_device);
    overlay_destroy_slot(slot);
    OvSprite* o = &s_ov[slot];
    VkBuffer sb; VkDeviceMemory sm; void* map = NULL;
    size_t bytes = (size_t)w * h * 4;
    if (!create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &sb, &sm, &map)) return 0;
    memcpy(map, rgba, bytes);
    VkImageCreateInfo ici={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ici.imageType=VK_IMAGE_TYPE_2D; ici.format=VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent.width=(uint32_t)w; ici.extent.height=(uint32_t)h; ici.extent.depth=1; ici.mipLevels=1; ici.arrayLayers=1; ici.samples=VK_SAMPLE_COUNT_1_BIT;
    ici.tiling=VK_IMAGE_TILING_OPTIMAL; ici.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT; ici.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(s_device,&ici,NULL,&o->img) != VK_SUCCESS) { vkDestroyBuffer(s_device,sb,NULL); vkFreeMemory(s_device,sm,NULL); return 0; }
    VkMemoryRequirements ir; vkGetImageMemoryRequirements(s_device,o->img,&ir);
    VkMemoryAllocateInfo ai={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize=ir.size; ai.memoryTypeIndex=find_mem_type(ir.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vkAllocateMemory(s_device,&ai,NULL,&o->mem); vkBindImageMemory(s_device,o->img,o->mem,0);
    VkCommandBuffer cmd = begin_one_shot();
    cmd_barrier(cmd,o->img,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,0,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy copy={0}; copy.imageSubresource.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; copy.imageSubresource.layerCount=1;
    copy.imageExtent.width=(uint32_t)w; copy.imageExtent.height=(uint32_t)h; copy.imageExtent.depth=1;
    vkCmdCopyBufferToImage(cmd,sb,o->img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
    cmd_barrier(cmd,o->img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
    end_one_shot_submit(cmd);
    vkDestroyBuffer(s_device,sb,NULL); vkUnmapMemory(s_device,sm); vkFreeMemory(s_device,sm,NULL);
    o->w = w; o->h = h;
    return 1;
}

void port_vk_overlay_draw(int slot, int x, int y)
{
    if (slot < 0 || slot >= PORT_VK_OVERLAY_SLOTS || !s_ov[slot].img) return;
    if (s_ovDrawCount >= PORT_VK_OVERLAY_DRAWS) return;
    s_ovDraws[s_ovDrawCount].slot = slot; s_ovDraws[s_ovDrawCount].x = x; s_ovDraws[s_ovDrawCount].y = y;
    s_ovDrawCount++;
}

/* Lets port_input.c lay out the overlay, then blits what it queued. dst is in TRANSFER_DST. */
static void overlay_record(VkCommandBuffer cmd, VkImage dst, uint32_t frameW, uint32_t frameH)
{
    VkOffset3D o0, o1;
    letterbox_dst(frameW, frameH, &o0, &o1);
    s_ovDrawCount = 0;
    Port_Input_DrawOverlay((int)s_extent.width, (int)s_extent.height, o0.x, o0.y, o1.x, o1.y);
    for (int i = 0; i < s_ovDrawCount; i++) {
        const OvSprite* o = &s_ov[s_ovDraws[i].slot];
        int x0 = s_ovDraws[i].x, y0 = s_ovDraws[i].y, x1 = x0 + o->w, y1 = y0 + o->h;
        int sx0 = 0, sy0 = 0;
        if (x0 < 0) { sx0 = -x0; x0 = 0; }
        if (y0 < 0) { sy0 = -y0; y0 = 0; }
        if (x1 > (int)s_extent.width) x1 = (int)s_extent.width;
        if (y1 > (int)s_extent.height) y1 = (int)s_extent.height;
        if (x1 <= x0 || y1 <= y0) continue;
        /* after the frame's blit (and the sprite before, which may overlap) */
        VkImageMemoryBarrier mb = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        mb.oldLayout = mb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        mb.srcQueueFamilyIndex = mb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        mb.image = dst; mb.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; mb.subresourceRange.levelCount = 1; mb.subresourceRange.layerCount = 1;
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &mb);
        VkImageBlit b = {0};
        b.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = 1;
        b.srcOffsets[0].x = sx0; b.srcOffsets[0].y = sy0;
        b.srcOffsets[1].x = sx0 + (x1 - x0); b.srcOffsets[1].y = sy0 + (y1 - y0); b.srcOffsets[1].z = 1;
        b.dstSubresource = b.srcSubresource;
        b.dstOffsets[0].x = x0; b.dstOffsets[0].y = y0;
        b.dstOffsets[1].x = x1; b.dstOffsets[1].y = y1; b.dstOffsets[1].z = 1;
        vkCmdBlitImage(cmd, o->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    }
    s_ovDrawCount = 0;
}

int port_vk_init(SDL_Window* window)
{
    if (!window) return 0;
    if (s_vkOk) return 1;
    s_window_for_surface = window;

    Uint32 extCount = 0;
    const char* const* exts = SDL_Vulkan_GetInstanceExtensions(&extCount);
    if (!exts || extCount == 0) { fprintf(stderr, "[vk] no SDL Vulkan extensions\n"); return 0; }

    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "swe1r-port"; app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app; ici.enabledExtensionCount = extCount; ici.ppEnabledExtensionNames = exts;
    if (vkCreateInstance(&ici, NULL, &s_instance) != VK_SUCCESS) { fprintf(stderr, "[vk] vkCreateInstance failed\n"); return 0; }

    if (!SDL_Vulkan_CreateSurface(window, s_instance, NULL, &s_surface)) { fprintf(stderr, "[vk] SDL_Vulkan_CreateSurface failed: %s\n", SDL_GetError()); return 0; }

    uint32_t pdCount = 0; vkEnumeratePhysicalDevices(s_instance, &pdCount, NULL);
    if (pdCount == 0) { fprintf(stderr, "[vk] no physical device\n"); return 0; }
    VkPhysicalDevice* pds = (VkPhysicalDevice*)malloc(sizeof(VkPhysicalDevice)*pdCount);
    vkEnumeratePhysicalDevices(s_instance, &pdCount, pds); s_phys = pds[0]; free(pds);

    uint32_t qCount = 0; vkGetPhysicalDeviceQueueFamilyProperties(s_phys, &qCount, NULL);
    VkQueueFamilyProperties* qps = (VkQueueFamilyProperties*)malloc(sizeof(VkQueueFamilyProperties)*qCount);
    vkGetPhysicalDeviceQueueFamilyProperties(s_phys, &qCount, qps);
    s_queueFamily = UINT32_MAX;
    for (uint32_t i=0;i<qCount;i++) { VkBool32 present=0; vkGetPhysicalDeviceSurfaceSupportKHR(s_phys,i,s_surface,&present); if ((qps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) { s_queueFamily = i; break; } }
    free(qps);
    if (s_queueFamily == UINT32_MAX) { fprintf(stderr, "[vk] no graphics+present queue\n"); return 0; }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = s_queueFamily; qci.queueCount = 1; qci.pQueuePriorities = &prio;
    const char* devExts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci; dci.enabledExtensionCount = 1; dci.ppEnabledExtensionNames = devExts;
    if (vkCreateDevice(s_phys, &dci, NULL, &s_device) != VK_SUCCESS) { fprintf(stderr, "[vk] vkCreateDevice failed\n"); return 0; }
    vkGetDeviceQueue(s_device, s_queueFamily, 0, &s_queue);

    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.queueFamilyIndex = s_queueFamily; pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    vkCreateCommandPool(s_device, &pci, NULL, &s_cmdPool);
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = s_cmdPool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
    vkAllocateCommandBuffers(s_device, &cai, &s_cmd);
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; fci.flags = VK_FENCE_CREATE_SIGNALED_BIT; vkCreateFence(s_device, &fci, NULL, &s_fence);
    VkSemaphoreCreateInfo sci2 = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    vkCreateSemaphore(s_device,&sci2,NULL,&s_imgAvail); vkCreateSemaphore(s_device,&sci2,NULL,&s_renderDone);

    if (!create_swapchain(window)) return 0;

    s_vcap = 4*1024*1024; s_icap = 1024*1024;
    create_buffer(s_vcap, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &s_vbuf,&s_vmem,&s_vmap);
    create_buffer(s_icap, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &s_ibuf,&s_imem,&s_imap);

    if (!create_pipeline_objects()) { fprintf(stderr, "[vk] pipeline creation failed\n"); return 0; }

    VkDescriptorPoolSize ps={VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096};
    VkDescriptorPoolCreateInfo dpci={VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dpci.maxSets=4096; dpci.poolSizeCount=1; dpci.pPoolSizes=&ps;
    vkCreateDescriptorPool(s_device,&dpci,NULL,&s_descPool);

    uint32_t white = 0xFFFFFFFFu;
    s_whiteTex = port_vk_create_texture_rgba(&white,1,1,4);
    s_boundTex = s_whiteTex;

    s_vkOk = 1;
    fprintf(stderr, "[vk] initialized %ux%u swapchain images=%u (gpu draw path)\n", s_extent.width, s_extent.height, s_swapImageCount);
    return 1;
}

static VkDescriptorSet s_currentDescSet = VK_NULL_HANDLE;
static uint32_t s_currentTex = 0;
static uint32_t s_currentAddr = 0;

static void bind_texture(uint32_t texId)
{
    if (texId == 0 || texId >= 4096 || !s_textures[texId].used) texId = s_whiteTex;
    uint32_t addr = ((port_ddraw_tss_address_u()==3)?1u:0u) | ((port_ddraw_tss_address_v()==3)?2u:0u);
    if (s_currentDescSet != VK_NULL_HANDLE && s_currentTex == texId && s_currentAddr == addr) return;
    /* Free old set by resetting pool? Simpler: allocate a new set. We'll reset pool per frame. */
    s_currentDescSet = make_desc_set_for_texture(texId);
    s_currentTex = texId;
    s_currentAddr = addr;
    if (s_currentDescSet) vkCmdBindDescriptorSets(s_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pipeLayout, 0, 1, &s_currentDescSet, 0, NULL);
}

int port_vk_begin_frame(int w, int h, uint32_t clearRGBA)
{
    if (!s_vkOk) return 0;
    if (!ensure_rt(w,h)) return 0;
    vkWaitForFences(s_device,1,&s_fence,VK_TRUE,UINT64_MAX);
    vkResetFences(s_device,1,&s_fence);
    vkResetCommandBuffer(s_cmd,0);
    if (s_descPool) vkResetDescriptorPool(s_device,s_descPool,0);
    s_currentDescSet = VK_NULL_HANDLE; s_currentTex = 0; s_currentAddr = 0xFFFFFFFFu;

    VkCommandBufferBeginInfo bi={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(s_cmd,&bi);

    /* clear RT */
    cmd_barrier(s_cmd,s_rtImage,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkClearColorValue ccv; ccv.float32[0]=((clearRGBA>>0)&0xFF)/255.0f; ccv.float32[1]=((clearRGBA>>8)&0xFF)/255.0f; ccv.float32[2]=((clearRGBA>>16)&0xFF)/255.0f; ccv.float32[3]=((clearRGBA>>24)&0xFF)/255.0f;
    VkImageSubresourceRange rng={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    vkCmdClearColorImage(s_cmd,s_rtImage,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&ccv,1,&rng);
    cmd_barrier(s_cmd,s_rtImage,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    VkClearValue cvs[2];
    memset(cvs,0,sizeof(cvs));
    cvs[1].depthStencil.depth = 1.0f;
    cvs[1].depthStencil.stencil = 0;
    VkRenderPassBeginInfo rpbi={VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rpbi.renderPass=s_renderPass; rpbi.framebuffer=s_framebuffer; rpbi.renderArea.extent.width=(uint32_t)w; rpbi.renderArea.extent.height=(uint32_t)h;
    rpbi.clearValueCount = 2; rpbi.pClearValues = cvs;
    vkCmdBeginRenderPass(s_cmd,&rpbi,VK_SUBPASS_CONTENTS_INLINE);
    {
        VkPipeline p = s_pipeline;
        if (s_depthMode == 0) p = s_useBlend ? s_pipelineBlendNoDepth : s_pipelineNoBlendNoDepth;
        else if (s_depthMode == 1) p = s_useBlend ? s_pipelineBlendDepthTest : s_pipelineNoBlendDepthTest;
        else p = s_useBlend ? s_pipeline : s_pipelineNoBlend;
        vkCmdBindPipeline(s_cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,p);
    }
    VkViewport vp={0,0,(float)w,(float)h,0.0f,1.0f}; vkCmdSetViewport(s_cmd,0,1,&vp);
    VkRect2D sc={{0,0},{(uint32_t)w,(uint32_t)h}}; vkCmdSetScissor(s_cmd,0,1,&sc);

    s_voff = 0; s_ioff = 0;
    s_frameActive = 1;
    return 1;
}

int port_vk_draw_indexed_tl(const void* verts, int vcount, const uint16_t* indices, int icount, uint32_t texId, int alphaBlend)
{
    if (!s_vkOk || !s_frameActive || !verts || vcount <= 0 || !indices || icount <= 0) return 0;
    size_t vbytes = (size_t)vcount * sizeof(VkVertex);
    size_t ibytes = (size_t)icount * sizeof(uint16_t);
    /* align offsets */
    size_t voff = (s_voff + 15) & ~(size_t)15;
    size_t ioff = (s_ioff + 3) & ~(size_t)3;
    if (voff + vbytes > s_vcap || ioff + ibytes > s_icap) return 0; /* TODO: grow */
    memcpy((uint8_t*)s_vmap + voff, verts, vbytes);
    /* clear specular (offset 20, 4 bytes per 32-byte vertex) to avoid over-bright add */
    for (int vi = 0; vi < vcount; vi++) {
        uint32_t* v = (uint32_t*)((uint8_t*)s_vmap + voff + (size_t)vi * 32);
        v[5] = 0; /* specular */
    }
    memcpy((uint8_t*)s_imap + ioff, indices, ibytes);

    {
        VkPipeline p = s_pipeline;
        if (s_depthMode == 0) p = s_useBlend ? s_pipelineBlendNoDepth : s_pipelineNoBlendNoDepth;
        else if (s_depthMode == 1) p = s_useBlend ? s_pipelineBlendDepthTest : s_pipelineNoBlendDepthTest;
        else p = s_useBlend ? s_pipeline : s_pipelineNoBlend;
        vkCmdBindPipeline(s_cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,p);
    }
    bind_texture(texId);
    VkDeviceSize vbind = (VkDeviceSize)voff;
    vkCmdBindVertexBuffers(s_cmd,0,1,&s_vbuf,&vbind);
    vkCmdBindIndexBuffer(s_cmd,s_ibuf,(VkDeviceSize)ioff,VK_INDEX_TYPE_UINT16);
    PushPC pc; pc.screen[0]=(float)s_rtW; pc.screen[1]=(float)s_rtH; pc.useTex = (texId != 0); pc.alphaBlend = alphaBlend ? 1 : 0;
    vkCmdPushConstants(s_cmd,s_pipeLayout,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(pc),&pc);
    vkCmdDrawIndexed(s_cmd,(uint32_t)icount,1,0,0,0);

    s_voff = voff + vbytes;
    s_ioff = ioff + ibytes;
    return 1;
}

void port_vk_cancel_frame(void)
{
    if (!s_vkOk || !s_frameActive) return;
    vkCmdEndRenderPass(s_cmd);
    vkEndCommandBuffer(s_cmd);
    /* submit and wait to keep fence/state sane */
    VkSubmitInfo siSub={VK_STRUCTURE_TYPE_SUBMIT_INFO};
    siSub.commandBufferCount=1; siSub.pCommandBuffers=&s_cmd;
    vkQueueSubmit(s_queue,1,&siSub,s_fence);
    vkWaitForFences(s_device,1,&s_fence,VK_TRUE,UINT64_MAX);
    s_frameActive = 0;
}

int port_vk_end_frame_present(void)
{
    if (!s_vkOk || !s_frameActive) return 0;
    vkCmdEndRenderPass(s_cmd);

    /* blit RT to swapchain */
    uint32_t imgIndex=0;
    VkResult acq = ensure_swapchain() ? vkAcquireNextImageKHR(s_device, s_swapchain, UINT64_MAX, s_imgAvail, VK_NULL_HANDLE, &imgIndex)
                                      : VK_ERROR_OUT_OF_DATE_KHR;
    if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) {
        handle_present_result(acq);
        /* drop this frame, but submit it so the fence the next frame waits on gets signaled */
        vkEndCommandBuffer(s_cmd);
        VkSubmitInfo siDrop={VK_STRUCTURE_TYPE_SUBMIT_INFO};
        siDrop.commandBufferCount=1; siDrop.pCommandBuffers=&s_cmd;
        vkQueueSubmit(s_queue,1,&siDrop,s_fence);
        vkWaitForFences(s_device,1,&s_fence,VK_TRUE,UINT64_MAX);
        s_frameActive=0;
        return 0;
    }
    cmd_barrier(s_cmd, s_rtImage, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    cmd_barrier(s_cmd, s_swapImages[imgIndex], VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    clear_swap_image(s_cmd, s_swapImages[imgIndex]);
    VkImageBlit blit={0};
    blit.srcSubresource.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; blit.srcSubresource.layerCount=1; blit.srcOffsets[1].x=s_rtW; blit.srcOffsets[1].y=s_rtH; blit.srcOffsets[1].z=1;
    blit.dstSubresource.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; blit.dstSubresource.layerCount=1;
    letterbox_dst((uint32_t)s_rtW, (uint32_t)s_rtH, &blit.dstOffsets[0], &blit.dstOffsets[1]);
    vkCmdBlitImage(s_cmd, s_rtImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s_swapImages[imgIndex], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    overlay_record(s_cmd, s_swapImages[imgIndex], (uint32_t)s_rtW, (uint32_t)s_rtH);
    cmd_barrier(s_cmd, s_swapImages[imgIndex], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    cmd_barrier(s_cmd, s_rtImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    vkEndCommandBuffer(s_cmd);
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo siSub={VK_STRUCTURE_TYPE_SUBMIT_INFO};
    siSub.waitSemaphoreCount=1; siSub.pWaitSemaphores=&s_imgAvail; siSub.pWaitDstStageMask=&waitStage;
    siSub.commandBufferCount=1; siSub.pCommandBuffers=&s_cmd;
    siSub.signalSemaphoreCount=1; siSub.pSignalSemaphores=&s_renderDone;
    vkQueueSubmit(s_queue,1,&siSub,s_fence);
    vkWaitForFences(s_device,1,&s_fence,VK_TRUE,UINT64_MAX);
    VkPresentInfoKHR pi={VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount=1; pi.pWaitSemaphores=&s_renderDone;
    pi.swapchainCount=1; pi.pSwapchains=&s_swapchain; pi.pImageIndices=&imgIndex;
    handle_present_result(vkQueuePresentKHR(s_queue,&pi));
    s_frameActive = 0;
    return 1;
}

/* Keep old present-565 API working (used by port_ddraw.c) */
void port_vk_present_565(const void* pixels, int w, int h, int pitch)
{
    if (!s_vkOk || !pixels || w <= 0 || h <= 0) return;
    static VkBuffer sb; static VkDeviceMemory sm; static void* smap; static size_t ssize; static VkImage si; static VkDeviceMemory sim; static int sw,sh;
    if (w!=sw || h!=sh) {
        if (sb) { vkDestroyBuffer(s_device,sb,NULL); sb=VK_NULL_HANDLE; }
        if (sm) { vkUnmapMemory(s_device,sm); vkFreeMemory(s_device,sm,NULL); sm=VK_NULL_HANDLE; smap=NULL; }
        if (si) { vkDestroyImage(s_device,si,NULL); si=VK_NULL_HANDLE; }
        if (sim) { vkFreeMemory(s_device,sim,NULL); sim=VK_NULL_HANDLE; }
        sw=w; sh=h; ssize=(size_t)w*h*4;
        create_buffer(ssize,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,&sb,&sm,&smap);
        VkImageCreateInfo ici={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ici.imageType=VK_IMAGE_TYPE_2D; ici.format=VK_FORMAT_R8G8B8A8_UNORM; ici.extent.width=w; ici.extent.height=h; ici.extent.depth=1; ici.mipLevels=1; ici.arrayLayers=1; ici.samples=VK_SAMPLE_COUNT_1_BIT; ici.tiling=VK_IMAGE_TILING_OPTIMAL; ici.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT; ici.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
        vkCreateImage(s_device,&ici,NULL,&si);
        VkMemoryRequirements ir; vkGetImageMemoryRequirements(s_device,si,&ir);
        VkMemoryAllocateInfo ai={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize=ir.size; ai.memoryTypeIndex=find_mem_type(ir.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vkAllocateMemory(s_device,&ai,NULL,&sim); vkBindImageMemory(s_device,si,sim,0);
        VkCommandBuffer cmd=begin_one_shot();
        cmd_barrier(cmd,si,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,0,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
        end_one_shot_submit(cmd);
    }
    uint8_t* dst=(uint8_t*)smap;
    for(int y=0;y<h;y++){
        const uint16_t* row=(const uint16_t*)((const uint8_t*)pixels + y*pitch);
        uint8_t* out=dst+(size_t)y*w*4;
        for(int x=0;x<w;x++){ uint16_t c=row[x]; out[x*4+0]=(uint8_t)(((c>>11)&0x1F)*255/31); out[x*4+1]=(uint8_t)(((c>>5)&0x3F)*255/63); out[x*4+2]=(uint8_t)((c&0x1F)*255/31); out[x*4+3]=255; }
    }
    uint32_t imgIndex=0;
    vkWaitForFences(s_device,1,&s_fence,VK_TRUE,UINT64_MAX);
    if (!ensure_swapchain()) return;
    VkResult acq = vkAcquireNextImageKHR(s_device, s_swapchain, UINT64_MAX, s_imgAvail, VK_NULL_HANDLE, &imgIndex);
    if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) { handle_present_result(acq); return; }
    vkResetFences(s_device,1,&s_fence);
    vkResetCommandBuffer(s_cmd,0);
    VkCommandBufferBeginInfo bi={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(s_cmd,&bi);
    VkBufferImageCopy copy={0}; copy.imageSubresource.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; copy.imageSubresource.layerCount=1; copy.imageExtent.width=(uint32_t)w; copy.imageExtent.height=(uint32_t)h; copy.imageExtent.depth=1;
    vkCmdCopyBufferToImage(s_cmd,sb,si,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
    cmd_barrier(s_cmd,si,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
    cmd_barrier(s_cmd,s_swapImages[imgIndex],VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,0,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
    clear_swap_image(s_cmd, s_swapImages[imgIndex]);
    VkImageBlit blit={0}; blit.srcSubresource.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; blit.srcSubresource.layerCount=1; blit.srcOffsets[1].x=w; blit.srcOffsets[1].y=h; blit.srcOffsets[1].z=1; blit.dstSubresource.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; blit.dstSubresource.layerCount=1;
    letterbox_dst((uint32_t)w, (uint32_t)h, &blit.dstOffsets[0], &blit.dstOffsets[1]);
    vkCmdBlitImage(s_cmd,si,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,s_swapImages[imgIndex],VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&blit,VK_FILTER_LINEAR);
    overlay_record(s_cmd, s_swapImages[imgIndex], (uint32_t)w, (uint32_t)h);
    cmd_barrier(s_cmd,s_swapImages[imgIndex],VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,VK_ACCESS_TRANSFER_WRITE_BIT,0,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    cmd_barrier(s_cmd,si,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_ACCESS_TRANSFER_READ_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
    vkEndCommandBuffer(s_cmd);
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo siSub={VK_STRUCTURE_TYPE_SUBMIT_INFO}; siSub.commandBufferCount=1; siSub.pCommandBuffers=&s_cmd;
    siSub.waitSemaphoreCount=1; siSub.pWaitSemaphores=&s_imgAvail; siSub.pWaitDstStageMask=&waitStage;
    vkQueueSubmit(s_queue,1,&siSub,s_fence);
    vkWaitForFences(s_device,1,&s_fence,VK_TRUE,UINT64_MAX);
    VkPresentInfoKHR pi={VK_STRUCTURE_TYPE_PRESENT_INFO_KHR}; pi.swapchainCount=1; pi.pSwapchains=&s_swapchain; pi.pImageIndices=&imgIndex; handle_present_result(vkQueuePresentKHR(s_queue,&pi));
}

void port_vk_shutdown(void)
{
    if (!s_device) return;
    vkDeviceWaitIdle(s_device);
    destroy_rt();
    for (uint32_t i=1;i<4096;i++) destroy_texture_slot(i);
    for (int i=0;i<PORT_VK_OVERLAY_SLOTS;i++) overlay_destroy_slot(i);
    if (s_pipeline) vkDestroyPipeline(s_device,s_pipeline,NULL);
    if (s_pipelineNoBlend) vkDestroyPipeline(s_device,s_pipelineNoBlend,NULL);
    if (s_pipelineBlendNoDepth) vkDestroyPipeline(s_device,s_pipelineBlendNoDepth,NULL);
    if (s_pipelineNoBlendNoDepth) vkDestroyPipeline(s_device,s_pipelineNoBlendNoDepth,NULL);
    if (s_pipelineBlendDepthTest) vkDestroyPipeline(s_device,s_pipelineBlendDepthTest,NULL);
    if (s_pipelineNoBlendDepthTest) vkDestroyPipeline(s_device,s_pipelineNoBlendDepthTest,NULL);
    if (s_pipeLayout) vkDestroyPipelineLayout(s_device,s_pipeLayout,NULL);
    if (s_renderPass) vkDestroyRenderPass(s_device,s_renderPass,NULL);
    for(int i=0;i<4;i++){ if (s_samplers[i]) vkDestroySampler(s_device,s_samplers[i],NULL); s_samplers[i]=VK_NULL_HANDLE; }
    s_sampler = VK_NULL_HANDLE;
    if (s_descPool) vkDestroyDescriptorPool(s_device,s_descPool,NULL);
    if (s_descLayout) vkDestroyDescriptorSetLayout(s_device,s_descLayout,NULL);
    if (s_vbuf) vkDestroyBuffer(s_device,s_vbuf,NULL);
    if (s_vmem) vkFreeMemory(s_device,s_vmem,NULL);
    if (s_ibuf) vkDestroyBuffer(s_device,s_ibuf,NULL);
    if (s_imem) vkFreeMemory(s_device,s_imem,NULL);
    if (s_fence) vkDestroyFence(s_device, s_fence, NULL);
    if (s_imgAvail) vkDestroySemaphore(s_device,s_imgAvail,NULL);
    if (s_renderDone) vkDestroySemaphore(s_device,s_renderDone,NULL);
    if (s_cmdPool) vkDestroyCommandPool(s_device, s_cmdPool, NULL);
    if (s_swapchain) vkDestroySwapchainKHR(s_device, s_swapchain, NULL);
    if (s_device) vkDestroyDevice(s_device, NULL);
    if (s_surface) vkDestroySurfaceKHR(s_instance, s_surface, NULL);
    if (s_instance) vkDestroyInstance(s_instance, NULL);
    s_vkOk = 0;
}
