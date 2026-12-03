/*
 * embed-vulkan - Lunivect inside a program that already has its own Vulkan device (Embedded mode,
 * 05-context-and-embedding §4.1). Only Core and GPU are linked: no Platform, no App.
 * SPDX-License-Identifier: MIT
 *
 * The host owns everything Vulkan: instance, device, queue, a render target image, the command
 * buffer and the submission. Each frame it clears its image, lets Lunivect record a quad into
 * the host's own command buffer (lnv_gpu_vulkan_set_command_buffer), submits, waits, reports the
 * frame complete (lnv_gpu_frame_completed) and reads the image back to check:
 *   - the quad is there (centre pixel is not the host's colour),
 *   - the host's clear survived around it (corners keep the host's colour),
 *   - with --validation (or LNV_TEST_VK_VALIDATION=1) the Khronos validation layer reports nothing.
 * It renders offscreen, so it runs on headless machines (lavapipe with --software).
 *
 * Options: --frames N (default 3), --software (a CPU device such as lavapipe), --validation.
 * The host loads Vulkan with the volk copy vendored with Lunivect (third_party/lnv_volk.h); a real
 * host uses its own loader and passes vkGetInstanceProcAddr in LnvGpuVulkanImport.
 */
#include "lunivect/gpu.h"
#include "lunivect/gpu_vulkan.h"
#include "lnv_volk.h"
#include "../hello-quad/shaders/generated/quad.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EV_SIZE 256u
static const unsigned char g_host_color[4] = {40, 40, 60, 255};

typedef struct Vertex { float x, y, r, g, b, a; } Vertex;
typedef struct Params { float xform[4]; } Params;

static const Vertex g_quad[6] = {
    {-0.5f, -0.5f, 0.95f, 0.30f, 0.25f, 1.0f}, {0.5f, -0.5f, 0.20f, 0.75f, 0.35f, 1.0f}, {0.5f, 0.5f, 0.20f, 0.45f, 0.95f, 1.0f},
    {-0.5f, -0.5f, 0.95f, 0.30f, 0.25f, 1.0f}, {0.5f, 0.5f, 0.20f, 0.45f, 0.95f, 1.0f}, {-0.5f, 0.5f, 0.95f, 0.85f, 0.20f, 1.0f},
};

/* ==== The host: plain Vulkan ===================================================================== */

typedef struct Host {
    PFN_vkGetInstanceProcAddr gipa;
    struct VolkInstanceTable it;
    struct VolkDeviceTable dt;
    VkInstance instance;
    VkDebugUtilsMessengerEXT messenger;
    VkPhysicalDevice phys;
    char device_name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    uint32_t qf;
    VkDevice device;
    VkQueue queue;
    VkImage image;
    VkDeviceMemory image_mem;
    VkBuffer buffer;
    VkDeviceMemory buffer_mem;
    unsigned char *mapped;
    VkCommandPool pool;
    VkCommandBuffer cb;
    VkFence fence;
    int validation_messages;
    char last_message[512];
} Host;

static VKAPI_ATTR VkBool32 VKAPI_CALL host_debug_cb(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                   VkDebugUtilsMessageTypeFlagsEXT types,
                                                   const VkDebugUtilsMessengerCallbackDataEXT *data, void *user)
{
    Host *h = (Host *)user;
    (void)severity;
    (void)types;
    h->validation_messages++;
    (void)snprintf(h->last_message, sizeof(h->last_message), "%s", data->pMessage != NULL ? data->pMessage : "");
    return VK_FALSE;
}

static uint32_t host_memory_type(Host *h, uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties mp;
    uint32_t i;
    h->it.vkGetPhysicalDeviceMemoryProperties(h->phys, &mp);
    for (i = 0; i < mp.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    }
    return UINT32_MAX;
}

/* A Vulkan 1.3 device with a graphics queue: a CPU device with `software`, otherwise a GPU
 * (falling back to a CPU device when there is none). */
static bool host_pick_device(Host *h, bool software)
{
    VkPhysicalDevice phys[16];
    uint32_t n = 16, pass, i;
    if (h->it.vkEnumeratePhysicalDevices(h->instance, &n, phys) < 0) return false;
    for (pass = 0; pass < 2 && h->phys == VK_NULL_HANDLE; ++pass) {
        for (i = 0; i < n && h->phys == VK_NULL_HANDLE; ++i) {
            VkPhysicalDeviceProperties p;
            VkQueueFamilyProperties qfp[16];
            uint32_t nq = 16, q;
            bool cpu;
            h->it.vkGetPhysicalDeviceProperties(phys[i], &p);
            cpu = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
            if (p.apiVersion < VK_API_VERSION_1_3) continue;
            if (software ? !cpu : (pass == 0 && cpu)) continue;
            h->it.vkGetPhysicalDeviceQueueFamilyProperties(phys[i], &nq, qfp);
            for (q = 0; q < nq; ++q) {
                if (qfp[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                    h->phys = phys[i];
                    h->qf = q;
                    (void)snprintf(h->device_name, sizeof(h->device_name), "%s", p.deviceName);
                    break;
                }
            }
        }
    }
    return h->phys != VK_NULL_HANDLE;
}

static bool host_create(Host *h, bool software, bool validation)
{
    PFN_vkCreateInstance create_instance;
    VkApplicationInfo app;
    VkInstanceCreateInfo ici;
    const char *layers[1] = {"VK_LAYER_KHRONOS_validation"};
    const char *exts[1] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qi;
    VkPhysicalDeviceVulkan13Features f13;
    VkDeviceCreateInfo dci;
    VkImageCreateInfo ii;
    VkBufferCreateInfo bi;
    VkMemoryRequirements mr;
    VkMemoryAllocateInfo mai;
    VkCommandPoolCreateInfo cpi;
    VkCommandBufferAllocateInfo cai;
    VkFenceCreateInfo fi;
    void *mapped = NULL;
    memset(h, 0, sizeof(*h));
    if (lnv_volk_load_loader(&h->gipa) != VK_SUCCESS) return false;
    create_instance = (PFN_vkCreateInstance)h->gipa(VK_NULL_HANDLE, "vkCreateInstance");
    memset(&app, 0, sizeof(app));
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "Lunivect embed-vulkan host";
    app.apiVersion = VK_API_VERSION_1_3;
    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    if (validation) {
        ici.enabledLayerCount = 1;
        ici.ppEnabledLayerNames = layers;
        ici.enabledExtensionCount = 1;
        ici.ppEnabledExtensionNames = exts;
    }
    if (create_instance(&ici, NULL, &h->instance) != VK_SUCCESS) return false;
    lnv_volk_load_tables(h->gipa, h->instance, VK_NULL_HANDLE, &h->it, NULL);
    if (validation) {
        VkDebugUtilsMessengerCreateInfoEXT mi;
        memset(&mi, 0, sizeof(mi));
        mi.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        mi.pfnUserCallback = host_debug_cb;
        mi.pUserData = h;
        if (h->it.vkCreateDebugUtilsMessengerEXT(h->instance, &mi, NULL, &h->messenger) != VK_SUCCESS) return false;
    }
    if (!host_pick_device(h, software)) return false;
    memset(&qi, 0, sizeof(qi));
    qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qi.queueFamilyIndex = h->qf;
    qi.queueCount = 1;
    qi.pQueuePriorities = &prio;
    memset(&f13, 0, sizeof(f13));
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    f13.dynamicRendering = VK_TRUE;   /* Lunivect renders with dynamic rendering */
    memset(&dci, 0, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &f13;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qi;
    if (h->it.vkCreateDevice(h->phys, &dci, NULL, &h->device) != VK_SUCCESS) return false;
    lnv_volk_load_tables(h->gipa, h->instance, h->device, NULL, &h->dt);
    h->dt.vkGetDeviceQueue(h->device, h->qf, 0, &h->queue);

    memset(&ii, 0, sizeof(ii));
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R8G8B8A8_UNORM;
    ii.extent.width = EV_SIZE;
    ii.extent.height = EV_SIZE;
    ii.extent.depth = 1;
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (h->dt.vkCreateImage(h->device, &ii, NULL, &h->image) != VK_SUCCESS) return false;
    h->dt.vkGetImageMemoryRequirements(h->device, h->image, &mr);
    memset(&mai, 0, sizeof(mai));
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = host_memory_type(h, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mai.memoryTypeIndex == UINT32_MAX) mai.memoryTypeIndex = host_memory_type(h, mr.memoryTypeBits, 0);
    if (h->dt.vkAllocateMemory(h->device, &mai, NULL, &h->image_mem) != VK_SUCCESS) return false;
    if (h->dt.vkBindImageMemory(h->device, h->image, h->image_mem, 0) != VK_SUCCESS) return false;

    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = (VkDeviceSize)EV_SIZE * EV_SIZE * 4u;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (h->dt.vkCreateBuffer(h->device, &bi, NULL, &h->buffer) != VK_SUCCESS) return false;
    h->dt.vkGetBufferMemoryRequirements(h->device, h->buffer, &mr);
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex =
        host_memory_type(h, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mai.memoryTypeIndex == UINT32_MAX) return false;
    if (h->dt.vkAllocateMemory(h->device, &mai, NULL, &h->buffer_mem) != VK_SUCCESS) return false;
    if (h->dt.vkBindBufferMemory(h->device, h->buffer, h->buffer_mem, 0) != VK_SUCCESS) return false;
    if (h->dt.vkMapMemory(h->device, h->buffer_mem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) return false;
    h->mapped = (unsigned char *)mapped;

    memset(&cpi, 0, sizeof(cpi));
    cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = h->qf;
    if (h->dt.vkCreateCommandPool(h->device, &cpi, NULL, &h->pool) != VK_SUCCESS) return false;
    memset(&cai, 0, sizeof(cai));
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = h->pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    if (h->dt.vkAllocateCommandBuffers(h->device, &cai, &h->cb) != VK_SUCCESS) return false;
    memset(&fi, 0, sizeof(fi));
    fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    return h->dt.vkCreateFence(h->device, &fi, NULL, &h->fence) == VK_SUCCESS;
}

static void host_destroy(Host *h)
{
    if (h->device != VK_NULL_HANDLE) {
        (void)h->dt.vkDeviceWaitIdle(h->device);
        if (h->fence != VK_NULL_HANDLE) h->dt.vkDestroyFence(h->device, h->fence, NULL);
        if (h->pool != VK_NULL_HANDLE) h->dt.vkDestroyCommandPool(h->device, h->pool, NULL);
        if (h->buffer != VK_NULL_HANDLE) h->dt.vkDestroyBuffer(h->device, h->buffer, NULL);
        if (h->buffer_mem != VK_NULL_HANDLE) h->dt.vkFreeMemory(h->device, h->buffer_mem, NULL);
        if (h->image != VK_NULL_HANDLE) h->dt.vkDestroyImage(h->device, h->image, NULL);
        if (h->image_mem != VK_NULL_HANDLE) h->dt.vkFreeMemory(h->device, h->image_mem, NULL);
        h->dt.vkDestroyDevice(h->device, NULL);
    }
    if (h->instance != VK_NULL_HANDLE) {
        if (h->messenger != VK_NULL_HANDLE) h->it.vkDestroyDebugUtilsMessengerEXT(h->instance, h->messenger, NULL);
        h->it.vkDestroyInstance(h->instance, NULL);
    }
}

static void host_barrier(Host *h, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags src_stage, VkAccessFlags src,
                         VkPipelineStageFlags dst_stage, VkAccessFlags dst)
{
    VkImageMemoryBarrier b;
    memset(&b, 0, sizeof(b));
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = h->image;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    h->dt.vkCmdPipelineBarrier(h->cb, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &b);
}

/* ==== Lunivect's part ============================================================================ */

typedef struct Lnv {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvGpuShader vs, ps;
    LnvGpuPipeline pipeline;
    LnvGpuTexture target;
} Lnv;

static bool lnv_setup(Lnv *l, Host *h)
{
    LnvGpuVulkanImport imp;
    LnvGpuVulkanImageImport img;
    LnvGpuShaderDesc sd;
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    static const LnvGpuVertexBufferLayout vb = {sizeof(Vertex), LNV_GPU_STEP_VERTEX};
    static const LnvGpuVertexAttribute attrs[2] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT4, 8, 0}};
    memset(&imp, 0, sizeof(imp));
    imp.size = (uint32_t)sizeof(imp);
    imp.get_instance_proc_addr = h->gipa;
    imp.instance = h->instance;
    imp.physical_device = h->phys;
    imp.device = h->device;
    imp.queue_family = h->qf;
    imp.api_version = VK_API_VERSION_1_3;
    imp.flags = LNV_GPU_VULKAN_IMPORT_DYNAMIC_RENDERING;
    if (lnv_gpu_device_import_vulkan(l->ctx, &imp, NULL, &l->dev) != LNV_OK) return false;
    memset(&img, 0, sizeof(img));
    img.size = (uint32_t)sizeof(img);
    img.image = h->image;
    img.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    img.width = EV_SIZE;
    img.height = EV_SIZE;
    img.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    img.initial_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;   /* the host hands it over in this layout */
    img.final_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;     /* and gets it back in it */
    img.debug_name = "host image";
    if (lnv_gpu_texture_import_vulkan(l->dev, &img, &l->target) != LNV_OK) return false;
    if (!lnv_shader_quad_vs_main(LNV_GPU_SHADER_SPIRV, &sd) || lnv_gpu_shader_create(l->dev, &sd, &l->vs) != LNV_OK) return false;
    if (!lnv_shader_quad_ps_main(LNV_GPU_SHADER_SPIRV, &sd) || lnv_gpu_shader_create(l->dev, &sd, &l->ps) != LNV_OK) return false;
    memset(&pd, 0, sizeof(pd));
    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = l->vs;
    pd.fragment_shader = l->ps;
    pd.vertex_buffers = &vb;
    pd.vertex_buffer_count = 1;
    pd.attributes = attrs;
    pd.attribute_count = 2;
    pd.color_targets = &ct;
    pd.color_target_count = 1;
    pd.debug_name = "embed-vulkan quad";
    return lnv_gpu_pipeline_create(l->dev, &pd, &l->pipeline) == LNV_OK;
}

/* Record the quad into the host's command buffer, inside a Lunivect frame. */
static bool lnv_draw(Lnv *l, Host *h, uint32_t frame_index, uint64_t *out_frame)
{
    LnvGpuFrameInfo info;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuTransient vt;
    Params p;
    double angle = (double)frame_index * 0.5235987755982988;   /* 30 degrees a frame */
    if (lnv_gpu_begin_frame(l->dev, &info) != LNV_OK) return false;
    *out_frame = info.frame;
    if (lnv_gpu_vulkan_set_command_buffer(l->dev, h->cb) != LNV_OK) return false;
    if (lnv_gpu_acquire_command_buffer(l->dev, &cmd) != LNV_OK) return false;
    if (lnv_gpu_frame_alloc(l->dev, sizeof(g_quad), 16, &vt) != LNV_OK) return false;
    memcpy(vt.data, g_quad, sizeof(g_quad));
    p.xform[0] = (float)cos(angle);
    p.xform[1] = (float)sin(angle);
    p.xform[2] = 1.0f;
    p.xform[3] = 0.0f;
    memset(&att, 0, sizeof(att));
    att.texture = l->target;
    att.load = LNV_GPU_LOAD_LOAD;   /* keep what the host drew */
    att.store = LNV_GPU_STORE_STORE;
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, l->pipeline);
    lnv_gpu_cmd_set_viewport(cmd, 0.0f, 0.0f, (float)EV_SIZE, (float)EV_SIZE, 0.0f, 1.0f);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    if (lnv_gpu_submit(l->dev, cmd) != LNV_OK) return false;   /* records into h->cb; submits nothing */
    return lnv_gpu_end_frame(l->dev) == LNV_OK;
}

static bool env_on(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] == '1';
}

static const unsigned char *pixel(const Host *h, uint32_t x, uint32_t y) { return h->mapped + ((size_t)y * EV_SIZE + x) * 4u; }

int main(int argc, char **argv)
{
    Host h;
    Lnv l;
    uint32_t frames = 3, f;
    bool software = false, validation = env_on("LNV_TEST_VK_VALIDATION"), ok = true;
    int arg;
    for (arg = 1; arg < argc; ++arg) {
        if (strcmp(argv[arg], "--software") == 0) software = true;
        else if (strcmp(argv[arg], "--validation") == 0) validation = true;
        else if (strcmp(argv[arg], "--frames") == 0 && arg + 1 < argc) frames = (uint32_t)strtoul(argv[++arg], NULL, 10);
        else {
            fprintf(stderr, "usage: embed-vulkan [--frames N] [--software] [--validation]\n");
            return 2;
        }
    }
    if (!host_create(&h, software, validation)) {
        fprintf(stderr, "embed-vulkan: the host could not create a Vulkan 1.3 device%s\n", software ? " (CPU device)" : "");
        host_destroy(&h);
        return 1;
    }
    memset(&l, 0, sizeof(l));
    if (lnv_context_create(NULL, &l.ctx) != LNV_OK || !lnv_setup(&l, &h)) {
        fprintf(stderr, "embed-vulkan: Lunivect setup failed: %s\n", l.ctx != NULL ? lnv_context_last_error(l.ctx) : "no context");
        ok = false;
    }
    for (f = 0; ok && f < frames; ++f) {
        VkCommandBufferBeginInfo cbi;
        VkClearColorValue clear;
        VkImageSubresourceRange range;
        VkBufferImageCopy copy;
        VkMemoryBarrier mb;
        VkSubmitInfo si;
        uint64_t lnv_frame = 0;
        const unsigned char *centre, *corner;
        memset(&cbi, 0, sizeof(cbi));
        cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        ok = h.dt.vkBeginCommandBuffer(h.cb, &cbi) == VK_SUCCESS;
        if (!ok) break;
        /* the host's own drawing: a clear */
        host_barrier(&h, f == 0 ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        clear.float32[0] = (float)g_host_color[0] / 255.0f;
        clear.float32[1] = (float)g_host_color[1] / 255.0f;
        clear.float32[2] = (float)g_host_color[2] / 255.0f;
        clear.float32[3] = 1.0f;
        memset(&range, 0, sizeof(range));
        range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        range.levelCount = 1;
        range.layerCount = 1;
        h.dt.vkCmdClearColorImage(h.cb, h.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
        host_barrier(&h, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        /* Lunivect records its quad into the same command buffer */
        if (!lnv_draw(&l, &h, f, &lnv_frame)) {
            fprintf(stderr, "embed-vulkan: Lunivect frame failed: %s\n", lnv_context_last_error(l.ctx));
            ok = false;
            (void)h.dt.vkEndCommandBuffer(h.cb);
            break;
        }
        /* the host reads its image back */
        host_barrier(&h, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_ACCESS_TRANSFER_READ_BIT);
        memset(&copy, 0, sizeof(copy));
        copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.imageSubresource.layerCount = 1;
        copy.imageExtent.width = EV_SIZE;
        copy.imageExtent.height = EV_SIZE;
        copy.imageExtent.depth = 1;
        h.dt.vkCmdCopyImageToBuffer(h.cb, h.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, h.buffer, 1, &copy);
        memset(&mb, 0, sizeof(mb));
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        h.dt.vkCmdPipelineBarrier(h.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        ok = h.dt.vkEndCommandBuffer(h.cb) == VK_SUCCESS;
        memset(&si, 0, sizeof(si));
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &h.cb;
        ok = ok && h.dt.vkQueueSubmit(h.queue, 1, &si, h.fence) == VK_SUCCESS;
        ok = ok && h.dt.vkWaitForFences(h.device, 1, &h.fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
        ok = ok && h.dt.vkResetFences(h.device, 1, &h.fence) == VK_SUCCESS;
        ok = ok && h.dt.vkResetCommandBuffer(h.cb, 0) == VK_SUCCESS;
        if (!ok) {
            fprintf(stderr, "embed-vulkan: the host's submission failed\n");
            break;
        }
        lnv_gpu_frame_completed(l.dev, lnv_frame);   /* the host tells Lunivect the frame is done */
        centre = pixel(&h, EV_SIZE / 2u, EV_SIZE / 2u);
        corner = pixel(&h, 2, 2);
        if (memcmp(corner, g_host_color, 4) != 0 || memcmp(centre, g_host_color, 3) == 0 || centre[3] != 255) {
            fprintf(stderr, "embed-vulkan: frame %u: corner %u,%u,%u,%u (want the host's %u,%u,%u,%u), centre %u,%u,%u,%u (want the quad)\n",
                    (unsigned)f, corner[0], corner[1], corner[2], corner[3], g_host_color[0], g_host_color[1], g_host_color[2],
                    g_host_color[3], centre[0], centre[1], centre[2], centre[3]);
            ok = false;
        } else if (f + 1u == frames) {
            printf("embed-vulkan: %u frames on %s; centre %u,%u,%u (the quad), corners %u,%u,%u (the host's clear)\n",
                   (unsigned)frames, h.device_name, centre[0], centre[1], centre[2], corner[0], corner[1], corner[2]);
        }
    }
    if (l.dev != NULL) {
        lnv_gpu_pipeline_destroy(l.dev, l.pipeline);
        lnv_gpu_shader_destroy(l.dev, l.vs);
        lnv_gpu_shader_destroy(l.dev, l.ps);
        lnv_gpu_texture_destroy(l.dev, l.target);   /* Lunivect's views only; the image stays the host's */
        (void)h.dt.vkDeviceWaitIdle(h.device);       /* the import contract: the host makes the GPU idle */
        lnv_gpu_device_destroy(l.dev);
    }
    lnv_context_destroy(l.ctx);
    if (validation) {
        if (h.validation_messages != 0) {
            fprintf(stderr, "embed-vulkan: %d validation message(s); the last: %s\n", h.validation_messages, h.last_message);
            ok = false;
        } else {
            printf("embed-vulkan: validation layer: no messages\n");
        }
    }
    host_destroy(&h);
    return ok ? 0 : 1;
}
