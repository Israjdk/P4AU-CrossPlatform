// The NVN present pass (docs/nvn/ANDROID-PORT.md A2; DEBUG-2.md #79): the window texture drawn into the swapchain
// image by a render pass instead of vkCmdBlitImage.
// - Rotated by the swapchain's preTransform: phones scan out portrait, and a pre-rotated image goes to the display
//   controller as is (the compositor rotates otherwise, on the GPU whenever system UI is on top).
// - Fit with bars: a 16:9 picture on a 19.5:9 screen keeps its shape.
// - Alpha 1: an Android surface may take the image's alpha as transparency (compositeAlpha INHERIT), and the game's
//   final image has no meaningful alpha.
// On by default on Android. NX_PRESENT_PASS=1 turns it on elsewhere (checking it on the Mac), =0 off (the blit).
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "netplay/netplay.h"
#include "netplay/red.h"
#include "nvn_vk.h"
#include "inline_text.h"
#include "platform.h"
#include "touch_layout.h"

namespace nx::nvn {

using namespace nx::vk;

namespace {

// glslc -O --target-env=vulkan1.0 of present.vert:
//   #version 450
//   // A triangle covering the target; uv 0..1 across it (y down, as Vulkan framebuffer coordinates).
//   layout(location = 0) out vec2 uv;
//   void main() {
//       vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
//       uv = p;
//       gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
//   }
const uint32_t kVertex[] = {
    0x07230203, 0x00010000, 0x000d000b, 0x0000002f, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001,
    0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0008000f, 0x00000000,
    0x00000004, 0x6e69616d, 0x00000000, 0x0000000c, 0x00000018, 0x00000020, 0x00040047, 0x0000000c, 0x0000000b,
    0x0000002a, 0x00040047, 0x00000018, 0x0000001e, 0x00000000, 0x00030047, 0x0000001e, 0x00000002, 0x00050048,
    0x0000001e, 0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x0000001e, 0x00000001, 0x0000000b, 0x00000001,
    0x00050048, 0x0000001e, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000001e, 0x00000003, 0x0000000b,
    0x00000004, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020,
    0x00040017, 0x00000007, 0x00000006, 0x00000002, 0x00040015, 0x0000000a, 0x00000020, 0x00000001, 0x00040020,
    0x0000000b, 0x00000001, 0x0000000a, 0x0004003b, 0x0000000b, 0x0000000c, 0x00000001, 0x0004002b, 0x0000000a,
    0x0000000e, 0x00000001, 0x0004002b, 0x0000000a, 0x00000010, 0x00000002, 0x00040020, 0x00000017, 0x00000003,
    0x00000007, 0x0004003b, 0x00000017, 0x00000018, 0x00000003, 0x00040017, 0x0000001a, 0x00000006, 0x00000004,
    0x00040015, 0x0000001b, 0x00000020, 0x00000000, 0x0004002b, 0x0000001b, 0x0000001c, 0x00000001, 0x0004001c,
    0x0000001d, 0x00000006, 0x0000001c, 0x0006001e, 0x0000001e, 0x0000001a, 0x00000006, 0x0000001d, 0x0000001d,
    0x00040020, 0x0000001f, 0x00000003, 0x0000001e, 0x0004003b, 0x0000001f, 0x00000020, 0x00000003, 0x0004002b,
    0x0000000a, 0x00000021, 0x00000000, 0x0004002b, 0x00000006, 0x00000023, 0x40000000, 0x0004002b, 0x00000006,
    0x00000025, 0x3f800000, 0x0004002b, 0x00000006, 0x00000028, 0x00000000, 0x00040020, 0x0000002c, 0x00000003,
    0x0000001a, 0x0005002c, 0x00000007, 0x0000002e, 0x00000025, 0x00000025, 0x00050036, 0x00000002, 0x00000004,
    0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x0000000a, 0x0000000d, 0x0000000c, 0x000500c4,
    0x0000000a, 0x0000000f, 0x0000000d, 0x0000000e, 0x000500c7, 0x0000000a, 0x00000011, 0x0000000f, 0x00000010,
    0x0004006f, 0x00000006, 0x00000012, 0x00000011, 0x000500c7, 0x0000000a, 0x00000014, 0x0000000d, 0x00000010,
    0x0004006f, 0x00000006, 0x00000015, 0x00000014, 0x00050050, 0x00000007, 0x00000016, 0x00000012, 0x00000015,
    0x0003003e, 0x00000018, 0x00000016, 0x0005008e, 0x00000007, 0x00000024, 0x00000016, 0x00000023, 0x00050083,
    0x00000007, 0x00000027, 0x00000024, 0x0000002e, 0x00050051, 0x00000006, 0x00000029, 0x00000027, 0x00000000,
    0x00050051, 0x00000006, 0x0000002a, 0x00000027, 0x00000001, 0x00070050, 0x0000001a, 0x0000002b, 0x00000029,
    0x0000002a, 0x00000028, 0x00000025, 0x00050041, 0x0000002c, 0x0000002d, 0x00000020, 0x00000021, 0x0003003e,
    0x0000002d, 0x0000002b, 0x000100fd, 0x00010038,
};

// The picture: tools/shaders/present/present.frag, kFragment.
#include "nvn_present_spirv.inc"
// The touch controls: tools/shaders/overlay/overlay.vert + overlay.frag (one small quad per shape).
#include "nvn_overlay_spirv.inc"

constexpr size_t kOverlayMax = 64;  // OverlayShape count per frame (custom layouts can add many buttons)

struct Push {
    float rot[4], off[4], box[4], crop[4];
};

struct OverlayVert {
    float pos[2], local[2], info[4];  // info: radius, opacity, flags (style | kind << 4 | pressed << 8), pixel size
    uint32_t label;                    // up to six 5-bit glyphs (overlay.vert reads it as uint)
};

#include "nvn_fsr_spirv.inc"

struct Pass {
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkRenderPass render_pass = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout overlay_layout = VK_NULL_HANDLE;
    VkPipeline overlay = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    std::vector<VkImageView> views;
    std::vector<VkFramebuffer> framebuffers;
    VkExtent2D extent{};
    VkSurfaceTransformFlagBitsKHR transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    bool failed = false;
    // FSR 1 (NX_FSR=1): EASU draws the shown part of the texture, upscaled, into `inter` (the size of the picture on
    // the target); the main pass then sharpens it (RCAS) into the swapchain image.
    VkRenderPass easu_pass = VK_NULL_HANDLE;
    VkPipeline easu = VK_NULL_HANDLE, rcas = VK_NULL_HANDLE;
    VkImage inter = VK_NULL_HANDLE;
    VkDeviceMemory inter_memory = VK_NULL_HANDLE;
    VkImageView inter_view = VK_NULL_HANDLE;
    VkFramebuffer inter_fb = VK_NULL_HANDLE;
    uint32_t inter_w = 0, inter_h = 0;
    bool fsr_logged = false;
} g;

bool fsr_on() {
    static const bool on = [] {
        const char* e = std::getenv("NX_FSR");
        return e && e[0] == '1';
    }();
    return on;
}

float fsr_sharpness() {  // stops of sharpening: 0 the most, 2 none (FSR's own default is 0.2)
    static const float v = [] {
        const char* e = std::getenv("NX_FSR_SHARP");
        return e ? std::max(0.0f, std::min(2.0f, float(std::atof(e)))) : 0.2f;
    }();
    return v;
}

// The intermediate image for a picture of w x h pixels on the target, made again when the size changes.
bool fsr_inter(uint32_t w, uint32_t h) {
    if (g.inter && g.inter_w == w && g.inter_h == h) return true;
    VkDevice d = vk_device();
    if (g.inter) {  // a new size means a new window: the swapchain was remade, which waited for the queue
        p_vkDestroyFramebuffer(d, g.inter_fb, nullptr);
        p_vkDestroyImageView(d, g.inter_view, nullptr);
        p_vkDestroyImage(d, g.inter, nullptr);
        p_vkFreeMemory(d, g.inter_memory, nullptr);
        g.inter = VK_NULL_HANDLE, g.inter_view = VK_NULL_HANDLE, g.inter_fb = VK_NULL_HANDLE;
        g.inter_memory = VK_NULL_HANDLE;
    }
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D, ci.format = VK_FORMAT_R16G16B16A16_SFLOAT, ci.extent = {w, h, 1};
    ci.mipLevels = 1, ci.arrayLayers = 1, ci.samples = VK_SAMPLE_COUNT_1_BIT, ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (p_vkCreateImage(d, &ci, nullptr, &g.inter) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    p_vkGetImageMemoryRequirements(d, g.inter, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size, ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (p_vkAllocateMemory(d, &ai, nullptr, &g.inter_memory) != VK_SUCCESS) return false;
    p_vkBindImageMemory(d, g.inter, g.inter_memory, 0);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = g.inter, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = ci.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (p_vkCreateImageView(d, &vi, nullptr, &g.inter_view) != VK_SUCCESS) return false;
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = g.easu_pass, fi.attachmentCount = 1, fi.pAttachments = &g.inter_view;
    fi.width = w, fi.height = h, fi.layers = 1;
    if (p_vkCreateFramebuffer(d, &fi, nullptr, &g.inter_fb) != VK_SUCCESS) return false;
    g.inter_w = w, g.inter_h = h;
    return true;
}

VkShaderModule module(const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    p_vkCreateShaderModule(vk_device(), &ci, nullptr, &m);
    return m;
}

void destroy_targets() {
    VkDevice d = vk_device();
    for (VkFramebuffer f : g.framebuffers) p_vkDestroyFramebuffer(d, f, nullptr);
    for (VkImageView v : g.views) p_vkDestroyImageView(d, v, nullptr);
    g.framebuffers.clear(), g.views.clear();
    if (g.inter_fb) p_vkDestroyFramebuffer(d, g.inter_fb, nullptr);
    if (g.inter_view) p_vkDestroyImageView(d, g.inter_view, nullptr);
    if (g.inter) p_vkDestroyImage(d, g.inter, nullptr);
    if (g.inter_memory) p_vkFreeMemory(d, g.inter_memory, nullptr);
    g.inter_fb = VK_NULL_HANDLE, g.inter_view = VK_NULL_HANDLE, g.inter = VK_NULL_HANDLE;
    g.inter_memory = VK_NULL_HANDLE, g.inter_w = g.inter_h = 0;
}

// A full-target triangle drawn with the fragment shader `code` in render pass `pass` (g.layout).
bool build_pipeline(VkRenderPass pass, const uint32_t* code, size_t bytes, VkPipeline* out) {
    VkDevice d = vk_device();
    VkShaderModule vs = module(kVertex, sizeof kVertex), fs = module(code, bytes);
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT, stages[0].module = vs, stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT, stages[1].module = fs, stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1, cb.pAttachments = &blend;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2, ds.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount = 2, gp.pStages = stages;
    gp.pVertexInputState = &vin, gp.pInputAssemblyState = &ia, gp.pViewportState = &vp;
    gp.pRasterizationState = &rs, gp.pMultisampleState = &ms, gp.pColorBlendState = &cb, gp.pDynamicState = &ds;
    gp.layout = g.layout, gp.renderPass = pass;
    VkResult r = p_vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gp, nullptr, out);
    p_vkDestroyShaderModule(d, vs, nullptr);
    p_vkDestroyShaderModule(d, fs, nullptr);
    return r == VK_SUCCESS;
}

// The touch-control overlay: per-shape quads in one vertex buffer, premultiplied alpha over the picture. The fragment
// shader only runs inside the small quads, not on every screen pixel.
bool build_overlay_pipeline(VkRenderPass pass, VkPipeline* out) {
    VkDevice d = vk_device();
    if (!g.overlay_layout) {
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        if (p_vkCreatePipelineLayout(d, &pli, nullptr, &g.overlay_layout) != VK_SUCCESS) return false;
    }
    VkShaderModule vs = module(kOverlayVert, sizeof kOverlayVert), fs = module(kOverlayFrag, sizeof kOverlayFrag);
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT, stages[0].module = vs, stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT, stages[1].module = fs, stages[1].pName = "main";
    VkVertexInputBindingDescription bind{0, sizeof(OverlayVert), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attr[4] = {
        {0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, 8},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16},
        {3, 0, VK_FORMAT_R32_UINT, 32}};
    VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vin.vertexBindingDescriptionCount = 1, vin.pVertexBindingDescriptions = &bind;
    vin.vertexAttributeDescriptionCount = 4, vin.pVertexAttributeDescriptions = attr;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = VK_TRUE;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1, cb.pAttachments = &blend;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2, ds.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount = 2, gp.pStages = stages;
    gp.pVertexInputState = &vin, gp.pInputAssemblyState = &ia, gp.pViewportState = &vp;
    gp.pRasterizationState = &rs, gp.pMultisampleState = &ms, gp.pColorBlendState = &cb, gp.pDynamicState = &ds;
    gp.layout = g.overlay_layout, gp.renderPass = pass;
    VkResult r = p_vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gp, nullptr, out);
    p_vkDestroyShaderModule(d, vs, nullptr);
    p_vkDestroyShaderModule(d, fs, nullptr);
    return r == VK_SUCCESS;
}

// FSR's render pass (RGBA16F, left readable by the main pass) and the two pipelines.
bool make_fsr() {
    VkDevice d = vk_device();
    VkAttachmentDescription color{};
    color.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkSubpassDependency dep[2] = {};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL, dep[0].dstSubpass = 0;  // the last frame's RCAS has read it
    dep[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[1].srcSubpass = 0, dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;  // RCAS reads what EASU wrote
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpi.attachmentCount = 1, rpi.pAttachments = &color;
    rpi.subpassCount = 1, rpi.pSubpasses = &sub;
    rpi.dependencyCount = 2, rpi.pDependencies = dep;
    if (p_vkCreateRenderPass(d, &rpi, nullptr, &g.easu_pass) != VK_SUCCESS) return false;
    return build_pipeline(g.easu_pass, kEasu, sizeof kEasu, &g.easu) &&
           build_pipeline(g.render_pass, kRcas, sizeof kRcas, &g.rcas);
}

bool make_pipeline(VkFormat format) {
    VkDevice d = vk_device();
    VkAttachmentDescription color{};
    color.format = format;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    // CLEAR to black: the picture is scissored to its box (skipping the bars' fragments) and the overlay draws over it.
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpi.attachmentCount = 1, rpi.pAttachments = &color;
    rpi.subpassCount = 1, rpi.pSubpasses = &sub;
    rpi.dependencyCount = 1, rpi.pDependencies = &dep;
    if (p_vkCreateRenderPass(d, &rpi, nullptr, &g.render_pass) != VK_SUCCESS) return false;

    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (p_vkCreateSampler(d, &si, nullptr, &g.sampler) != VK_SUCCESS) return false;
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                      VK_SHADER_STAGE_FRAGMENT_BIT, &g.sampler};
    VkDescriptorSetLayoutCreateInfo dli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dli.bindingCount = 1, dli.pBindings = &b;
    if (p_vkCreateDescriptorSetLayout(d, &dli, nullptr, &g.set_layout) != VK_SUCCESS) return false;
    VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1, pli.pSetLayouts = &g.set_layout;
    pli.pushConstantRangeCount = 1, pli.pPushConstantRanges = &push;
    if (p_vkCreatePipelineLayout(d, &pli, nullptr, &g.layout) != VK_SUCCESS) return false;

    VkResult ok = build_pipeline(g.render_pass, kFragment, sizeof kFragment, &g.pipeline) ? VK_SUCCESS : VK_ERROR_UNKNOWN;
    if (ok == VK_SUCCESS && !build_overlay_pipeline(g.render_pass, &g.overlay)) {
        log("nvn/vk: overlay pipeline unavailable: touch controls hidden");
        g.overlay = VK_NULL_HANDLE;
    }
    if (ok == VK_SUCCESS && fsr_on() && !make_fsr()) log("nvn/vk: FSR unavailable: plain scaling");
    g.format = format;
    return ok == VK_SUCCESS;
}

}  // namespace

std::atomic<bool>& fps_overlay_state() {
    static std::atomic<bool> on{[] {
        const char* e = std::getenv("NX_SHOW_FPS");
        return e && e[0] == '1';
    }()};
    return on;
}

std::atomic<uint32_t>& fps_overlay_rate_state() {
    static std::atomic<uint32_t> rate{0};
    return rate;
}

bool fps_overlay_wanted() { return fps_overlay_state().load(std::memory_order_relaxed); }
void set_fps_overlay(bool on) {
    fps_overlay_state().store(on, std::memory_order_relaxed);
    if (!on) fps_overlay_rate_state().store(0, std::memory_order_relaxed);
}
uint32_t fps_overlay_rate() { return fps_overlay_rate_state().load(std::memory_order_relaxed); }

namespace {
struct PingHud {
    int ms = -1;  // -1 while measuring
    int rollback = 0;
    bool has_rollback = false;
};

bool ping_overlay_enabled() {
    static const bool on = [] {
        const char* e = std::getenv("NX_PING_OVERLAY");
        return !(e && e[0] == '0');
    }();
    return on;
}

bool ping_overlay_session() {  // the pass is enabled for the whole rollback session
    return ping_overlay_enabled() &&
           (nx::red::active() || (nx::netplay::active() && !nx::netplay::session_over()));
}

bool ping_hud_value(PingHud& v) {
    // Like the PC overlay: only during rollback online fights (not in menus, lobbies or offline).
    if (!ping_overlay_enabled()) return false;
    const bool is_red = nx::red::active() && nx::red::in_battle();
    const bool is_netplay = nx::netplay::active() && !nx::netplay::session_over() && nx::netplay::in_battle();
    if (!is_red && !is_netplay) return false;
    const uint64_t rtt = is_red ? nx::red::rtt_ns() : nx::netplay::rtt_ns();
    v.ms = rtt ? std::min(999, int((rtt + 500'000ull) / 1'000'000ull)) : -1;
    v.rollback = std::clamp(is_red ? nx::red::rollback_frames() : nx::netplay::rollback_frames(), 0, 12);
    v.has_rollback = true;
    return true;
}

// One line of the small blue netplay HUD ("PING 12MS  ROLLBACK 2F"). Style 4 labels hold at most four 8-bit
// glyphs (the font has more than 31 glyphs), so long words are split into contiguous chunks on one centred line.
void add_ping_line(plat::OverlayShape* shapes, size_t& count, size_t max, const PingHud& hud, float cx, float cy,
                   float r, float aspect) {
    std::vector<std::vector<plat::Glyph>> words;
    words.push_back({plat::kGlyphP, plat::kGlyphI, plat::kGlyphN, plat::kGlyphG});
    std::vector<plat::Glyph> ping_word;
    char digits[8];
    if (hud.ms < 0) {
        ping_word = {plat::kGlyphMinus, plat::kGlyphMinus, plat::kGlyphM, plat::kGlyphS};
    } else {
        const int len = std::snprintf(digits, sizeof digits, "%d", std::clamp(hud.ms, 0, 999));
        for (int i = 0; i < len; i++) ping_word.push_back(plat::Glyph(plat::kGlyphDigit0 + (digits[i] - '0')));
        ping_word.push_back(plat::kGlyphM);
        ping_word.push_back(plat::kGlyphS);
    }
    words.push_back(std::move(ping_word));
    if (hud.has_rollback) {
        words.push_back({plat::kGlyphR, plat::kGlyphO, plat::kGlyphL, plat::kGlyphL,
                         plat::kGlyphB, plat::kGlyphA, plat::kGlyphC, plat::kGlyphK});
        std::vector<plat::Glyph> rb_word;
        const int len = std::snprintf(digits, sizeof digits, "%d", std::clamp(hud.rollback, 0, 99));
        for (int i = 0; i < len; i++) rb_word.push_back(plat::Glyph(plat::kGlyphDigit0 + (digits[i] - '0')));
        rb_word.push_back(plat::kGlyphF);
        words.push_back(std::move(rb_word));
    }

    struct Chunk {
        uint32_t label;
        int start;
        int glyphs;
    };
    std::vector<Chunk> chunks;
    int cursor = 0;
    for (const auto& w : words) {
        if (w.empty()) continue;
        for (size_t off = 0; off < w.size(); off += 4) {
            const size_t n = std::min<size_t>(4, w.size() - off);
            uint32_t label = 0;
            for (size_t i = 0; i < n; i++) label |= uint32_t(w[off + i]) << (8 * i);
            chunks.push_back({label, cursor, int(n)});
            cursor += int(6 * n);
        }
        cursor += 4;  // extra blank columns between words (on top of the 1-column inter-glyph gap)
    }
    if (chunks.empty()) return;
    const float total = float(chunks.back().start + 6 * chunks.back().glyphs - 1);
    const float cell = r * 0.11f;
    for (const Chunk& c : chunks) {
        if (count >= max) break;
        const float center = -total * 0.5f + float(c.start) + float(6 * c.glyphs - 1) * 0.5f;
        shapes[count++] = {cx + center * cell / aspect, cy, r, 1.0f, c.label, 4, 0, 0};
    }
}

uint32_t text_glyph(char ch) {
    unsigned char c = static_cast<unsigned char>(ch);
    if (c >= 'a' && c <= 'z') return 55 + uint32_t(c - 'a');
    if (c == ' ') return 54;
    switch (c) {
        case 'A': return 1; case 'B': return 2; case 'X': return 3; case 'Y': return 4;
        case 'L': return 5; case 'R': return 6; case 'Z': return 7; case '+': return 8; case '-': return 9;
        case 'O': return 25; case 'M': return 26; case 'C': return 27; case 'U': return 28; case 'S': return 29;
        case 'T': return 30; case 'P': return 31; case 'I': return 32; case 'N': return 33; case 'G': return 34;
        case 'K': return 35; case 'F': return 36; case 'D': return 37; case 'E': return 38; case 'H': return 39;
        case 'J': return 40; case 'Q': return 41; case 'V': return 42; case 'W': return 43; case '.': return 44;
        case ',': return 45; case '!': return 46; case '?': return 47; case ':': return 48; case '/': return 49;
        case '(': return 50; case ')': return 51; case '\'': return 52; case '_': return 53;
        default:
            if (c >= '0' && c <= '9') return 15 + uint32_t(c - '0');
            return 47;
    }
}

void add_text_line(plat::OverlayShape* shapes, size_t& count, size_t max, const std::string& text, float cx,
                   float cy, float r, float aspect) {
    if (text.empty()) return;
    std::vector<uint32_t> glyphs;
    glyphs.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            glyphs.push_back(text_glyph(char(c)));
            i++;
        } else {
            const size_t k = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
            glyphs.push_back(47);  // one '?' per non-ASCII codepoint
            i += std::min(k, text.size() - i);
        }
    }
    const size_t n = glyphs.size();
    const float total = float(n * 6 - 1);
    const float cell = r * 0.11f;
    for (size_t off = 0; off < n && count < max; off += 4) {
        const size_t k = std::min<size_t>(4, n - off);
        uint32_t label = 0;
        for (size_t i = 0; i < k; i++) label |= (glyphs[off + i] & 255u) << (8 * i);
        const float start = float(off * 6);
        const float center = -total * 0.5f + start + float(6 * k - 1) * 0.5f;
        shapes[count++] = {cx + center * cell / aspect, cy, r, 1.0f, label, 4, 0, 0};
    }
}

}  // namespace

bool ping_hud_wanted() { return ping_overlay_session(); }

bool present_pass_active() { return g.pipeline && !g.failed && !g.framebuffers.empty(); }

bool present_pass_wanted() {
    static const bool env_on = [] {
        const char* e = std::getenv("NX_PRESENT_PASS");
#if defined(__ANDROID__)
        return !e || e[0] != '0';
#else
        return e && e[0] == '1';
#endif
    }();
#if defined(__ANDROID__)
    return env_on || fps_overlay_wanted() || ping_hud_wanted() || nx::inline_text::active();
#else
    return env_on || fsr_on() || fps_overlay_wanted() || ping_hud_wanted() || nx::inline_text::active();
#endif
}

void present_pass_release() { destroy_targets(); }  // before the swapchain whose images they view is destroyed
bool present_pass_failed() { return g.failed; }

bool present_pass_targets(VkFormat format, const std::vector<VkImage>& images, VkExtent2D extent,
                          VkSurfaceTransformFlagBitsKHR transform) {
    if (!present_pass_wanted() || g.failed) return false;
    destroy_targets();
    if (g.format != format && g.pipeline) {  // a new swapchain format: a new render pass and pipeline
        VkDevice d = vk_device();
        p_vkDestroyPipeline(d, g.pipeline, nullptr);
        if (g.overlay) p_vkDestroyPipeline(d, g.overlay, nullptr);
        p_vkDestroyRenderPass(d, g.render_pass, nullptr);
        g.pipeline = VK_NULL_HANDLE, g.overlay = VK_NULL_HANDLE, g.render_pass = VK_NULL_HANDLE;
        if (g.easu) p_vkDestroyPipeline(d, g.easu, nullptr);
        if (g.rcas) p_vkDestroyPipeline(d, g.rcas, nullptr);
        if (g.easu_pass) p_vkDestroyRenderPass(d, g.easu_pass, nullptr);
        g.easu = g.rcas = VK_NULL_HANDLE, g.easu_pass = VK_NULL_HANDLE;
    }
    if (!g.pipeline && !make_pipeline(format)) {
        log("nvn/vk: present pass unavailable: frames are blitted");
        g.failed = true;
        return false;
    }
    VkDevice d = vk_device();
    for (VkImage img : images) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = img, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView v = VK_NULL_HANDLE;
        p_vkCreateImageView(d, &vi, nullptr, &v);
        g.views.push_back(v);
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = g.render_pass, fi.attachmentCount = 1, fi.pAttachments = &v;
        fi.width = extent.width, fi.height = extent.height, fi.layers = 1;
        VkFramebuffer fb = VK_NULL_HANDLE;
        if (p_vkCreateFramebuffer(d, &fi, nullptr, &fb) != VK_SUCCESS) return false;
        g.framebuffers.push_back(fb);
    }
    g.extent = extent, g.transform = transform;
    return true;
}

bool present_pass_record(VkCommandBuffer cb, GpuImage& src, const int32_t* crop, uint32_t index) {
    if (!g.pipeline || index >= g.framebuffers.size() || !src.view || src.levels != 1 || src.layers != 1 ||
        src.view_type != VK_IMAGE_VIEW_TYPE_2D || !(src.aspect & VK_IMAGE_ASPECT_COLOR_BIT))
        return false;
    transition(cb, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    // The set and the overlay vertices come from this submit's slot (descriptor pool and upload ring, reset when the
    // slot is retired): nothing a frame still in flight reads is written. Per swapchain image they were not safe
    // (MAILBOX can hand an image back before the frame that last drew into it finished; review of DEBUG-2.md #88).
    VkDescriptorSet set = descriptor_set(g.set_layout);
    VkDescriptorImageInfo ii{g.sampler, src.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set, w.dstBinding = 0, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    p_vkUpdateDescriptorSets(vk_device(), 1, &w, 0, nullptr);

    Push p{};
    // Host uv -> upright uv, undoing the clockwise turn the display applies (as vk_present.cpp).
    static const float kRot[4][6] = {{1, 0, 0, 1, 0, 0}, {0, -1, 1, 0, 0, 1}, {-1, 0, 0, -1, 1, 1}, {0, 1, -1, 0, 1, 0}};
    int r = g.transform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR    ? 1
            : g.transform == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR ? 2
            : g.transform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR ? 3
                                                                     : 0;
    std::memcpy(p.rot, kRot[r], 4 * sizeof(float));
    p.off[0] = kRot[r][4], p.off[1] = kRot[r][5];
    // The part of the texture shown (nvnWindowSetCrop), fit into the upright target keeping its aspect.
    float cx = 0, cy = 0, cw = float(src.width), ch = float(src.height);
    if (crop && crop[2] > 0 && crop[3] > 0 && crop[0] + crop[2] <= int32_t(src.width) &&
        crop[1] + crop[3] <= int32_t(src.height))
        cx = float(crop[0]), cy = float(crop[1]), cw = float(crop[2]), ch = float(crop[3]);
    bool sideways = r == 1 || r == 3;
    float tw = float(sideways ? g.extent.height : g.extent.width), th = float(sideways ? g.extent.width : g.extent.height);
    // NX_STRETCH (the launcher's "Pantalla completa"): 0 keeps the picture's aspect with bars on a wider (or taller)
    // screen; 1 stretches it over the whole screen; 2 fills the screen keeping the aspect, cutting what overflows
    // (on a 20:9 phone, a band at the top and bottom of a 16:9 picture).
    static const int fill = [] {
        const char* e = std::getenv("NX_STRETCH");
        return e ? std::atoi(e) : 0;
    }();
    if (fill == 2) {
        const float over = std::max(tw / cw, th / ch);
        const float fx = std::min(1.0f, tw / (cw * over)), fy = std::min(1.0f, th / (ch * over));
        cx += cw * (1 - fx) / 2, cy += ch * (1 - fy) / 2, cw *= fx, ch *= fy;
    }
    p.crop[0] = cx / float(src.width), p.crop[1] = cy / float(src.height);
    p.crop[2] = cw / float(src.width), p.crop[3] = ch / float(src.height);
    if (origin_lower_left())  // row 0 is the bottom of the picture (and the crop's y counts from it): read upwards
        p.crop[1] = (cy + ch) / float(src.height), p.crop[3] = -ch / float(src.height);
    float scale = std::min(tw / cw, th / ch), bw = fill ? 1 : cw * scale / tw, bh = fill ? 1 : ch * scale / th;
    p.box[0] = (1 - bw) / 2, p.box[1] = (1 - bh) / 2, p.box[2] = bw, p.box[3] = bh;
    const float aspect = tw / th;
    // The touch controls (platform_android_input.cpp), in upright uv; none elsewhere.
    plat::OverlayShape shapes[kOverlayMax];
    size_t count = plat::touch_overlay(shapes, kOverlayMax);
    // NX_SHOW_FPS=1 or the F1 menu's toggle: presents over the last second, top left.
    if (fps_overlay_wanted() && count < kOverlayMax) {
        static uint64_t t0 = plat::monotonic_ns(), frames = 0;
        static uint32_t fps = 0;
        uint64_t now = plat::monotonic_ns();
        frames++;
        if (now - t0 >= 1'000'000'000ull) {
            fps = uint32_t((frames * 1'000'000'000ull + (now - t0) / 2) / (now - t0));
            fps_overlay_rate_state().store(fps, std::memory_order_relaxed);
            frames = 0;
            t0 = now;
        }
        uint32_t v = std::min<uint32_t>(fps, 99);
        uint32_t label = (plat::kGlyphDigit0 + v / 10) | (plat::kGlyphDigit0 + v % 10) << 5;
        shapes[count++] = {0.20f, 0.05f, 0.035f, 0.0f, label};
    }
    // In-game rollback HUD, bottom centre of the picture: small blue "PING 12MS  ROLLBACK 2F" like the PC
    // overlay, only during online fights. Rollback is the pending remote-input frames (0 perfect .. 12 max).
    PingHud hud;
    if (count + 8 <= kOverlayMax && ping_hud_value(hud)) {
        // Anchor to the picture's box (p.box, upright uv) so letterboxed / pillarboxed screens keep the HUD on the
        // game picture, scaled with its height.
        const float bx = p.box[0] + p.box[2] * 0.5f;
        const float by = p.box[1] + p.box[3] * 0.960f;
        const float br = 0.0195f * std::clamp(p.box[3], 0.25f, 1.0f);
        add_ping_line(shapes, count, kOverlayMax, hud, bx, by, br, aspect);
    }
    nx::inline_text::View prompt;
    if (count < kOverlayMax && nx::inline_text::view(prompt)) {
        const float bx = p.box[0] + p.box[2] * 0.5f;
#if defined(__ANDROID__)
        const float by = p.box[1] + p.box[3] * 0.28f;  // above the soft keyboard (it covers the lower half)
#else
        const float by = p.box[1] + p.box[3] * 0.5f;
#endif
        const float bh = std::clamp(p.box[3], 0.25f, 1.0f);
        plat::OverlayShape panel{};
        panel.x = bx, panel.y = by, panel.r = 1.0f, panel.alpha = 1.0f, panel.style = 5;
        panel.w = 0.64f, panel.h = 0.25f;
        shapes[count++] = panel;
        const std::string heading = !prompt.hint.empty() ? prompt.hint : (prompt.title.empty() ? "Chat" : prompt.title);
        add_text_line(shapes, count, kOverlayMax, heading, bx, by - 0.078f * bh, 0.032f * bh, aspect);
        std::string line = prompt.password ? std::string(prompt.text.size(), '*') : prompt.text;
        line += ((prompt.now_ms / 500) % 2) == 0 ? "_" : " ";
        add_text_line(shapes, count, kOverlayMax, line, bx, by + 0.008f * bh, 0.055f * bh, aspect);
        add_text_line(shapes, count, kOverlayMax, "ENTER OK   ESC CANCEL", bx, by + 0.088f * bh, 0.024f * bh,
                      aspect);
    }
    // One quad per shape in framebuffer space (rotation undone), with local coordinates for the shape fragment shader.
    std::vector<OverlayVert> overlay_verts;
    if (count && g.overlay) {
        overlay_verts.reserve(count * 6);
        auto host_uv = [r](float ux, float uy, float& ox, float& oy) {
            switch (r) {
                case 1: ox = 1.0f - uy; oy = ux; break;
                case 2: ox = 1.0f - ux; oy = 1.0f - uy; break;
                case 3: ox = uy; oy = 1.0f - ux; break;
                default: ox = ux; oy = uy; break;
            }
        };
        for (size_t k = 0; k < count; k++) {
            const plat::OverlayShape& s = shapes[k];
            if (s.r <= 0.0f) continue;
            const float lim = s.style == 0 ? s.r + 0.005f
                            : s.style == 4 ? s.r * 2.2f
                            : s.style == 5 ? 1.0f
                            : plat::touch_overlay_extent(s.r, s.kind) + 0.004f;
            const float hx = s.style == 5 ? s.w * 0.5f : lim / aspect;
            const float hy = s.style == 5 ? s.h * 0.5f : lim;
            const float alpha = std::clamp(s.alpha, 0.0f, 1.0f);
            const uint32_t flags = uint32_t(s.style & 15u) | uint32_t(s.kind & 15u) << 4 |
                                   uint32_t(s.pressed ? 1 : 0) << 8;
            auto vertex = [&](float sx, float sy) {
                float ux, uy;
                host_uv(s.x + sx * hx, s.y + sy * hy, ux, uy);
                return OverlayVert{{ux * 2.0f - 1.0f, uy * 2.0f - 1.0f}, {sx * lim, sy * lim},
                                   {s.r, alpha, float(flags), 1.0f / th}, s.label};
            };
            OverlayVert a = vertex(-1, -1), b = vertex(1, -1), c = vertex(1, 1), d = vertex(-1, 1);
            overlay_verts.push_back(a), overlay_verts.push_back(b), overlay_verts.push_back(c);
            overlay_verts.push_back(a), overlay_verts.push_back(c), overlay_verts.push_back(d);
        }
    }

    // FSR 1: upscale the shown part into `inter` (the picture's size on the target), then sharpen it in the main pass.
    uint32_t out_w = uint32_t(bw * tw + 0.5f), out_h = uint32_t(bh * th + 0.5f);
    VkDescriptorSet rcas_set = VK_NULL_HANDLE;
    if (g.easu && g.rcas && r == 0 && out_w > cw * 1.01f && out_h > ch * 1.01f && fsr_inter(out_w, out_h)) {
        if (!g.fsr_logged)
            log("nvn/vk: FSR 1: %.0fx%.0f -> %ux%u (sharpness %.2f stops)", cw, ch, out_w, out_h, fsr_sharpness()),
                g.fsr_logged = true;
        struct { float a[4], b[4], c[4], d[4]; } e{};
        e.a[0] = cw / float(out_w), e.a[1] = ch / float(out_h);
        e.a[2] = 0.5f * e.a[0] - 0.5f, e.a[3] = 0.5f * e.a[1] - 0.5f;
        e.b[0] = cx, e.b[1] = cy, e.b[2] = cw, e.b[3] = ch;
        VkRenderPassBeginInfo eb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        eb.renderPass = g.easu_pass, eb.framebuffer = g.inter_fb, eb.renderArea = {{0, 0}, {out_w, out_h}};
        p_vkCmdBeginRenderPass(cb, &eb, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport ev{0, 0, float(out_w), float(out_h), 0, 1};
        VkRect2D es{{0, 0}, {out_w, out_h}};
        p_vkCmdSetViewport(cb, 0, 1, &ev);
        p_vkCmdSetScissor(cb, 0, 1, &es);
        p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.easu);
        p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 0, 1, &set, 0, nullptr);
        p_vkCmdPushConstants(cb, g.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof e, &e);
        p_vkCmdDraw(cb, 3, 1, 0, 0);
        p_vkCmdEndRenderPass(cb);
        rcas_set = descriptor_set(g.set_layout);
        VkDescriptorImageInfo ri{g.sampler, g.inter_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet rw = w;
        rw.dstSet = rcas_set, rw.pImageInfo = &ri;
        p_vkUpdateDescriptorSets(vk_device(), 1, &rw, 0, nullptr);
        p.crop[0] = float(out_w), p.crop[1] = float(out_h), p.crop[2] = std::exp2(-fsr_sharpness()), p.crop[3] = 0;
    }

    VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass = g.render_pass, rb.framebuffer = g.framebuffers[index], rb.renderArea = {{0, 0}, g.extent};
    VkClearValue black{};
    black.color.float32[3] = 1.0f;  // the shader's bars were opaque black
    rb.clearValueCount = 1, rb.pClearValues = &black;
    p_vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport v{0, 0, float(g.extent.width), float(g.extent.height), 0, 1};
    // The shown picture sits in box (upright uv); undo the swapchain rotation to get its framebuffer-space rect.
    // Pixels outside it stay the black clear, so the full-screen triangle does not need to shade them.
    float x0 = 0, y0 = 0, x1 = 1, y1 = 1;
    if (!rcas_set && (p.box[2] < 0.9999f || p.box[3] < 0.9999f)) {
        const float bx = p.box[0], by = p.box[1], bw = p.box[2], bh = p.box[3];
        switch (r) {
            case 1: x0 = 1 - by - bh, x1 = 1 - by, y0 = bx, y1 = bx + bw; break;  // up = (v, 1 - u)
            case 2: x0 = 1 - bx - bw, x1 = 1 - bx, y0 = 1 - by - bh, y1 = 1 - by; break;
            case 3: x0 = by, x1 = by + bh, y0 = 1 - bx - bw, y1 = 1 - bx; break;  // up = (1 - v, u)
            default: x0 = bx, x1 = bx + bw, y0 = by, y1 = by + bh; break;
        }
    }
    const int32_t sx0 = std::clamp(int32_t(std::floor(x0 * g.extent.width)), 0, int32_t(g.extent.width));
    const int32_t sy0 = std::clamp(int32_t(std::floor(y0 * g.extent.height)), 0, int32_t(g.extent.height));
    const int32_t sx1 = std::clamp(int32_t(std::ceil(x1 * g.extent.width)), 0, int32_t(g.extent.width));
    const int32_t sy1 = std::clamp(int32_t(std::ceil(y1 * g.extent.height)), 0, int32_t(g.extent.height));
    VkRect2D sc{{sx0, sy0}, {uint32_t(std::max(0, sx1 - sx0)), uint32_t(std::max(0, sy1 - sy0))}};
    p_vkCmdSetViewport(cb, 0, 1, &v);
    p_vkCmdSetScissor(cb, 0, 1, &sc);
    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, rcas_set ? g.rcas : g.pipeline);
    VkDescriptorSet main_set = rcas_set ? rcas_set : set;
    p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 0, 1, &main_set, 0, nullptr);
    p_vkCmdPushConstants(cb, g.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
    p_vkCmdDraw(cb, 3, 1, 0, 0);
    if (!overlay_verts.empty()) {
        Upload vb = upload_alloc(overlay_verts.size() * sizeof(OverlayVert), 64);
        std::memcpy(vb.ptr, overlay_verts.data(), overlay_verts.size() * sizeof(OverlayVert));
        sc = {{0, 0}, g.extent};
        p_vkCmdSetScissor(cb, 0, 1, &sc);
        p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.overlay);
        p_vkCmdBindVertexBuffers(cb, 0, 1, &vb.buffer, &vb.offset);
        p_vkCmdDraw(cb, uint32_t(overlay_verts.size()), 1, 0, 0);
    }
    p_vkCmdEndRenderPass(cb);
    return true;
}

// NX_PRESENT_TEST=<w>x<h>[:<90|180|270>] (headless, with NX_DUMP_FRAMES): the pass draws into an offscreen image
// of that size and transform, and that image is dumped in place of the window texture. It checks the rotation, the
// fit and the alpha without a phone (a Galaxy S23 held sideways: 1080x2340:90).
GpuImage* present_pass_test_target() {
    static GpuImage img;
    static bool tried = false;
    if (tried) return img.image ? &img : nullptr;
    tried = true;
    const char* e = std::getenv("NX_PRESENT_TEST");
    uint32_t w = 0, h = 0, deg = 0;
    if (!e || std::sscanf(e, "%ux%u:%u", &w, &h, &deg) < 2 || !w || !h) return nullptr;
    VkDevice d = vk_device();
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D, ci.format = VK_FORMAT_R8G8B8A8_UNORM, ci.extent = {w, h, 1};
    ci.mipLevels = 1, ci.arrayLayers = 1, ci.samples = VK_SAMPLE_COUNT_1_BIT, ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (p_vkCreateImage(d, &ci, nullptr, &img.image) != VK_SUCCESS) return nullptr;
    VkMemoryRequirements req{};
    p_vkGetImageMemoryRequirements(d, img.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size, ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    p_vkAllocateMemory(d, &ai, nullptr, &img.memory);
    p_vkBindImageMemory(d, img.image, img.memory, 0);
    img.format = VK_FORMAT_R8G8B8A8_UNORM, img.width = w, img.height = h;
    VkSurfaceTransformFlagBitsKHR t = deg == 90    ? VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR
                                      : deg == 180 ? VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR
                                      : deg == 270 ? VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR
                                                   : VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    if (!present_pass_targets(img.format, {img.image}, {w, h}, t)) {
        log("nvn/vk: present test: the pass is off (NX_PRESENT_PASS=1)");
        return nullptr;
    }
    log("nvn/vk: present test: %ux%u, turned %u degrees", w, h, deg);
    return &img;
}

}  // namespace nx::nvn
