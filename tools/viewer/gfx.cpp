// heapray-view: Vulkan and window plumbing. Windowed mode follows Dear ImGui's
// example_glfw_vulkan (MIT); headless mode renders into an offscreen image.
#include "gfx.hpp"
#include "style.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_vulkan.h"

#define GLFW_INCLUDE_NONE
#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

namespace viewer {

namespace {

VkInstance g_instance = VK_NULL_HANDLE;
VkPhysicalDevice g_physical = VK_NULL_HANDLE;
VkDevice g_device = VK_NULL_HANDLE;
uint32_t g_queue_family = UINT32_MAX;
VkQueue g_queue = VK_NULL_HANDLE;
VkDescriptorPool g_pool = VK_NULL_HANDLE;
ImGui_ImplVulkanH_Window g_window;
constexpr uint32_t kMinImages = 2;
bool g_rebuild = false;
std::string g_error;

void check(VkResult r) {
    if (r == VK_SUCCESS) return;
    std::fprintf(stderr, "heapray-view: Vulkan error %d\n", int(r));
    if (r < 0) std::abort();
}

bool has_extension(const std::vector<VkExtensionProperties>& props, const char* name) {
    for (const auto& p : props)
        if (std::strcmp(p.extensionName, name) == 0) return true;
    return false;
}

// A discrete GPU if there is one, else an integrated one, else anything (llvmpipe).
// HEAPRAY_VK_DEVICE=substring picks by name.
VkPhysicalDevice pick_device(std::string* name) {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(g_instance, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(g_instance, &n, devs.data());
    const char* want = std::getenv("HEAPRAY_VK_DEVICE");
    VkPhysicalDevice best = VK_NULL_HANDLE;
    int best_score = -1;
    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 3
                    : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                                                                             : 1;
        if (want && std::strstr(p.deviceName, want)) score = 10;
        if (score > best_score) {
            best_score = score;
            best = d;
            *name = p.deviceName;
        }
    }
    return best;
}

bool setup_vulkan(std::vector<const char*> instance_ext, bool want_swapchain, std::string* device_name) {
    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> props(n);
    vkEnumerateInstanceExtensionProperties(nullptr, &n, props.data());
    if (has_extension(props, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
        instance_ext.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "heapRay";
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = uint32_t(instance_ext.size());
    ci.ppEnabledExtensionNames = instance_ext.data();
    if (vkCreateInstance(&ci, nullptr, &g_instance) != VK_SUCCESS) {
        g_error = "cannot create a Vulkan instance (is a Vulkan driver installed?)";
        return false;
    }
    g_physical = pick_device(device_name);
    if (!g_physical) {
        g_error = "no Vulkan device";
        return false;
    }
    g_queue_family = ImGui_ImplVulkanH_SelectQueueFamilyIndex(g_physical);
    if (g_queue_family == UINT32_MAX) {
        g_error = "no graphics queue on " + *device_name;
        return false;
    }
    std::vector<const char*> device_ext;
    if (want_swapchain) device_ext.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    float priority = 1;
    VkDeviceQueueCreateInfo qi{};
    qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qi.queueFamilyIndex = g_queue_family;
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{};
    di.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = uint32_t(device_ext.size());
    di.ppEnabledExtensionNames = device_ext.data();
    if (vkCreateDevice(g_physical, &di, nullptr, &g_device) != VK_SUCCESS) {
        g_error = "cannot create a Vulkan device on " + *device_name;
        return false;
    }
    vkGetDeviceQueue(g_device, g_queue_family, 0, &g_queue);

    VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE},
        {VK_DESCRIPTOR_TYPE_SAMPLER, IMGUI_IMPL_VULKAN_MINIMUM_SAMPLER_POOL_SIZE},
    };
    VkDescriptorPoolCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    for (auto& s : sizes) pi.maxSets += s.descriptorCount;
    pi.poolSizeCount = uint32_t(IM_COUNTOF(sizes));
    pi.pPoolSizes = sizes;
    check(vkCreateDescriptorPool(g_device, &pi, nullptr, &g_pool));
    return true;
}

void frame_render(ImGui_ImplVulkanH_Window* wd, ImDrawData* draw_data) {
    VkSemaphore acquired = wd->FrameSemaphores[wd->SemaphoreIndex].ImageAcquiredSemaphore;
    VkSemaphore done = wd->FrameSemaphores[wd->SemaphoreIndex].RenderCompleteSemaphore;
    VkResult err = vkAcquireNextImageKHR(g_device, wd->Swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &wd->FrameIndex);
    if (err == VK_ERROR_OUT_OF_DATE_KHR || err == VK_SUBOPTIMAL_KHR) g_rebuild = true;
    if (err == VK_ERROR_OUT_OF_DATE_KHR) return;
    if (err != VK_SUBOPTIMAL_KHR) check(err);
    ImGui_ImplVulkanH_Frame* fd = &wd->Frames[wd->FrameIndex];
    check(vkWaitForFences(g_device, 1, &fd->Fence, VK_TRUE, UINT64_MAX));
    check(vkResetFences(g_device, 1, &fd->Fence));
    check(vkResetCommandPool(g_device, fd->CommandPool, 0));
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(fd->CommandBuffer, &bi));
    VkRenderPassBeginInfo rp{};
    rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp.renderPass = wd->RenderPass;
    rp.framebuffer = fd->Framebuffer;
    rp.renderArea.extent = {uint32_t(wd->Width), uint32_t(wd->Height)};
    rp.clearValueCount = 1;
    rp.pClearValues = &wd->ClearValue;
    vkCmdBeginRenderPass(fd->CommandBuffer, &rp, VK_SUBPASS_CONTENTS_INLINE);
    ImGui_ImplVulkan_RenderDrawData(draw_data, fd->CommandBuffer);
    vkCmdEndRenderPass(fd->CommandBuffer);
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &acquired;
    si.pWaitDstStageMask = &stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &fd->CommandBuffer;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &done;
    check(vkEndCommandBuffer(fd->CommandBuffer));
    check(vkQueueSubmit(g_queue, 1, &si, fd->Fence));
}

void frame_present(ImGui_ImplVulkanH_Window* wd) {
    if (g_rebuild) return;
    VkSemaphore done = wd->FrameSemaphores[wd->SemaphoreIndex].RenderCompleteSemaphore;
    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &done;
    pi.swapchainCount = 1;
    pi.pSwapchains = &wd->Swapchain;
    pi.pImageIndices = &wd->FrameIndex;
    VkResult err = vkQueuePresentKHR(g_queue, &pi);
    if (err == VK_ERROR_OUT_OF_DATE_KHR || err == VK_SUBOPTIMAL_KHR) g_rebuild = true;
    if (err == VK_ERROR_OUT_OF_DATE_KHR) return;
    if (err != VK_SUBOPTIMAL_KHR) check(err);
    wd->SemaphoreIndex = (wd->SemaphoreIndex + 1) % wd->SemaphoreCount;
}

// ---- headless target
struct Offscreen {
    int w = 0, h = 0;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkBuffer readback = VK_NULL_HANDLE;
    VkDeviceMemory readback_mem = VK_NULL_HANDLE;
} g_off;

uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(g_physical, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}

bool setup_offscreen(int w, int h) {
    g_off.w = w;
    g_off.h = h;
    VkImageCreateInfo ii{};
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R8G8B8A8_UNORM;
    ii.extent = {uint32_t(w), uint32_t(h), 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    check(vkCreateImage(g_device, &ii, nullptr, &g_off.image));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(g_device, g_off.image, &req);
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ai.memoryTypeIndex == UINT32_MAX) ai.memoryTypeIndex = memory_type(req.memoryTypeBits, 0);
    check(vkAllocateMemory(g_device, &ai, nullptr, &g_off.memory));
    check(vkBindImageMemory(g_device, g_off.image, g_off.memory, 0));
    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = g_off.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = ii.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    check(vkCreateImageView(g_device, &vi, nullptr, &g_off.view));

    VkAttachmentDescription att{};
    att.format = ii.format;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkSubpassDependency dep{};
    dep.srcSubpass = 0;
    dep.dstSubpass = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rpi{};
    rpi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpi.attachmentCount = 1;
    rpi.pAttachments = &att;
    rpi.subpassCount = 1;
    rpi.pSubpasses = &sub;
    rpi.dependencyCount = 1;
    rpi.pDependencies = &dep;
    check(vkCreateRenderPass(g_device, &rpi, nullptr, &g_off.pass));
    VkFramebufferCreateInfo fi{};
    fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fi.renderPass = g_off.pass;
    fi.attachmentCount = 1;
    fi.pAttachments = &g_off.view;
    fi.width = uint32_t(w);
    fi.height = uint32_t(h);
    fi.layers = 1;
    check(vkCreateFramebuffer(g_device, &fi, nullptr, &g_off.fb));

    VkCommandPoolCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    ci.queueFamilyIndex = g_queue_family;
    check(vkCreateCommandPool(g_device, &ci, nullptr, &g_off.cmd_pool));
    VkCommandBufferAllocateInfo cai{};
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = g_off.cmd_pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    check(vkAllocateCommandBuffers(g_device, &cai, &g_off.cmd));
    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    check(vkCreateFence(g_device, &fci, nullptr, &g_off.fence));

    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = VkDeviceSize(w) * VkDeviceSize(h) * 4;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    check(vkCreateBuffer(g_device, &bi, nullptr, &g_off.readback));
    vkGetBufferMemoryRequirements(g_device, g_off.readback, &req);
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (ai.memoryTypeIndex == UINT32_MAX) return false;
    check(vkAllocateMemory(g_device, &ai, nullptr, &g_off.readback_mem));
    check(vkBindBufferMemory(g_device, g_off.readback, g_off.readback_mem, 0));
    return true;
}

void offscreen_render(ImDrawData* draw_data, bool read_back) {
    check(vkResetCommandBuffer(g_off.cmd, 0));
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(g_off.cmd, &bi));
    VkClearValue clear{};
    clear.color = {{0.059f, 0.059f, 0.059f, 1.0f}};
    VkRenderPassBeginInfo rp{};
    rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp.renderPass = g_off.pass;
    rp.framebuffer = g_off.fb;
    rp.renderArea.extent = {uint32_t(g_off.w), uint32_t(g_off.h)};
    rp.clearValueCount = 1;
    rp.pClearValues = &clear;
    vkCmdBeginRenderPass(g_off.cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
    ImGui_ImplVulkan_RenderDrawData(draw_data, g_off.cmd);
    vkCmdEndRenderPass(g_off.cmd);
    if (read_back) {
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {uint32_t(g_off.w), uint32_t(g_off.h), 1};
        vkCmdCopyImageToBuffer(g_off.cmd, g_off.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_off.readback, 1, &region);
    }
    check(vkEndCommandBuffer(g_off.cmd));
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g_off.cmd;
    check(vkQueueSubmit(g_queue, 1, &si, g_off.fence));
    check(vkWaitForFences(g_device, 1, &g_off.fence, VK_TRUE, UINT64_MAX));
    check(vkResetFences(g_device, 1, &g_off.fence));
}

void destroy_offscreen() {
    if (!g_off.image) return;
    vkDestroyBuffer(g_device, g_off.readback, nullptr);
    vkFreeMemory(g_device, g_off.readback_mem, nullptr);
    vkDestroyFence(g_device, g_off.fence, nullptr);
    vkDestroyCommandPool(g_device, g_off.cmd_pool, nullptr);
    vkDestroyFramebuffer(g_device, g_off.fb, nullptr);
    vkDestroyRenderPass(g_device, g_off.pass, nullptr);
    vkDestroyImageView(g_device, g_off.view, nullptr);
    vkDestroyImage(g_device, g_off.image, nullptr);
    vkFreeMemory(g_device, g_off.memory, nullptr);
    g_off = Offscreen{};
}

void glfw_error(int code, const char* text) { std::fprintf(stderr, "heapray-view: GLFW error %d: %s\n", code, text); }

}  // namespace

bool Gfx::init(const GfxOptions& o, std::string* error) {
    headless_ = o.headless;
    if (!headless_) {
        glfwSetErrorCallback(glfw_error);
        if (!glfwInit()) {
            *error = "cannot open a window (no display?). Use --screenshot for a picture without one.";
            return false;
        }
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        // The desktop's name for it: its entry and icon (packaging/) go by this id.
        glfwWindowHintString(GLFW_WAYLAND_APP_ID, HEAPRAY_APP_ID);
        glfwWindowHintString(GLFW_X11_CLASS_NAME, HEAPRAY_APP_ID);
        glfwWindowHintString(GLFW_X11_INSTANCE_NAME, HEAPRAY_APP_ID);
        scale_ = ImGui_ImplGlfw_GetContentScaleForMonitor(glfwGetPrimaryMonitor());
        if (scale_ <= 0) scale_ = 1;
        window_ = glfwCreateWindow(int(float(o.width) * scale_), int(float(o.height) * scale_), o.title.c_str(), nullptr, nullptr);
        if (!window_ || !glfwVulkanSupported()) {
            *error = "cannot open a Vulkan window";
            return false;
        }
        uint32_t n = 0;
        const char** ext = glfwGetRequiredInstanceExtensions(&n);
        if (!setup_vulkan(std::vector<const char*>(ext, ext + n), true, &device_name_)) {
            *error = g_error;
            return false;
        }
        VkSurfaceKHR surface;
        check(glfwCreateWindowSurface(g_instance, window_, nullptr, &surface));
        VkBool32 ok = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g_physical, g_queue_family, surface, &ok);
        if (!ok) {
            *error = "the Vulkan device cannot present to this window";
            return false;
        }
        int w, h;
        glfwGetFramebufferSize(window_, &w, &h);
        const VkFormat formats[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8_UNORM, VK_FORMAT_R8G8B8_UNORM};
        g_window.Surface = surface;
        g_window.SurfaceFormat = ImGui_ImplVulkanH_SelectSurfaceFormat(g_physical, surface, formats, IM_COUNTOF(formats),
                                                                       VK_COLORSPACE_SRGB_NONLINEAR_KHR);
        VkPresentModeKHR modes[] = {VK_PRESENT_MODE_FIFO_KHR};
        g_window.PresentMode = ImGui_ImplVulkanH_SelectPresentMode(g_physical, surface, modes, IM_COUNTOF(modes));
        ImGui_ImplVulkanH_CreateOrResizeWindow(g_instance, g_physical, g_device, &g_window, g_queue_family, nullptr, w, h,
                                               kMinImages, 0);
    } else {
        if (!setup_vulkan({}, false, &device_name_)) {
            *error = g_error;
            return false;
        }
        if (!setup_offscreen(o.width, o.height)) {
            *error = "cannot create the offscreen image";
            return false;
        }
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;   // no imgui.ini in the user's folder
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    set_display_scale(scale_);
    if (headless_) {
        io.DisplaySize = ImVec2(float(o.width), float(o.height));
        io.DeltaTime = 1.0f / 60;
    } else {
        ImGui_ImplGlfw_InitForVulkan(window_, true);
    }
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = VK_API_VERSION_1_2;
    ii.Instance = g_instance;
    ii.PhysicalDevice = g_physical;
    ii.Device = g_device;
    ii.QueueFamily = g_queue_family;
    ii.Queue = g_queue;
    ii.DescriptorPool = g_pool;
    ii.MinImageCount = kMinImages;
    ii.ImageCount = headless_ ? kMinImages : g_window.ImageCount;
    ii.PipelineInfoMain.RenderPass = headless_ ? g_off.pass : g_window.RenderPass;
    ii.PipelineInfoMain.Subpass = 0;
    ii.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    ii.CheckVkResultFn = check;
    ImGui_ImplVulkan_Init(&ii);
    initialized_ = true;
    return true;
}

void Gfx::request_close() {
    if (window_) glfwSetWindowShouldClose(window_, GLFW_TRUE);
}

void Gfx::run(const std::function<void()>& frame, const std::function<bool()>& may_close) {
    ImGui_ImplVulkanH_Window* wd = &g_window;
    while (true) {
        glfwPollEvents();
        if (glfwWindowShouldClose(window_)) {
            if (!may_close || may_close()) break;
            glfwSetWindowShouldClose(window_, GLFW_FALSE);
        }
        int w, h;
        glfwGetFramebufferSize(window_, &w, &h);
        if (w > 0 && h > 0 && (g_rebuild || wd->Width != w || wd->Height != h)) {
            ImGui_ImplVulkan_SetMinImageCount(kMinImages);
            ImGui_ImplVulkanH_CreateOrResizeWindow(g_instance, g_physical, g_device, wd, g_queue_family, nullptr, w, h, kMinImages, 0);
            wd->FrameIndex = 0;
            g_rebuild = false;
        }
        if (glfwGetWindowAttrib(window_, GLFW_ICONIFIED)) {
            ImGui_ImplGlfw_Sleep(10);
            continue;
        }
        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        frame();
        ImGui::Render();
        ImDrawData* dd = ImGui::GetDrawData();
        if (dd->DisplaySize.x > 0 && dd->DisplaySize.y > 0) {
            wd->ClearValue.color = {{0.059f, 0.059f, 0.059f, 1.0f}};
            frame_render(wd, dd);
            frame_present(wd);
        }
    }
}

bool Gfx::screenshot(const std::function<void()>& frame, int frames, const std::string& png, std::string* error) {
    for (int i = 0; i < frames; ++i) {
        ImGui_ImplVulkan_NewFrame();
        ImGui::NewFrame();
        frame();
        ImGui::Render();
        offscreen_render(ImGui::GetDrawData(), i == frames - 1 && !png.empty());
    }
    if (png.empty()) return true;
    void* data = nullptr;
    check(vkMapMemory(g_device, g_off.readback_mem, 0, VK_WHOLE_SIZE, 0, &data));
    std::vector<unsigned char> rgba(static_cast<unsigned char*>(data),
                                    static_cast<unsigned char*>(data) + size_t(g_off.w) * size_t(g_off.h) * 4);
    vkUnmapMemory(g_device, g_off.readback_mem);
    if (!write_png(png, g_off.w, g_off.h, rgba.data())) {
        *error = "cannot write " + png;
        return false;
    }
    return true;
}

Gfx::~Gfx() {
    if (g_device) vkDeviceWaitIdle(g_device);
    if (initialized_) {
        ImGui_ImplVulkan_Shutdown();
        if (!headless_) ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
    }
    if (g_device) {
        if (headless_) destroy_offscreen();
        else if (g_window.Swapchain) ImGui_ImplVulkanH_DestroyWindow(g_instance, g_device, &g_window, nullptr);
        if (g_window.Surface) vkDestroySurfaceKHR(g_instance, g_window.Surface, nullptr);
        vkDestroyDescriptorPool(g_device, g_pool, nullptr);
        vkDestroyDevice(g_device, nullptr);
    }
    if (g_instance) vkDestroyInstance(g_instance, nullptr);
    if (window_) glfwDestroyWindow(window_);
    if (!headless_) glfwTerminate();
}

// ---- PNG -------------------------------------------------------------------------------------

namespace {

uint32_t crc32(const unsigned char* p, size_t n, uint32_t crc = 0) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < n; ++i) crc = table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
    return ~crc;
}

void be32(std::vector<unsigned char>& v, uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<unsigned char>(x >> s));
}

void chunk(std::ofstream& f, const char* type, const std::vector<unsigned char>& data) {
    std::vector<unsigned char> c;
    be32(c, uint32_t(data.size()));
    c.insert(c.end(), type, type + 4);
    c.insert(c.end(), data.begin(), data.end());
    be32(c, crc32(c.data() + 4, c.size() - 4));
    f.write(reinterpret_cast<const char*>(c.data()), std::streamsize(c.size()));
}

}  // namespace

bool write_png(const std::string& path, int w, int h, const unsigned char* rgba) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    const unsigned char sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    f.write(reinterpret_cast<const char*>(sig), 8);
    std::vector<unsigned char> ihdr;
    be32(ihdr, uint32_t(w));
    be32(ihdr, uint32_t(h));
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});   // 8-bit RGBA
    chunk(f, "IHDR", ihdr);
    // Raw scanlines (filter 0), in stored (uncompressed) deflate blocks.
    std::vector<unsigned char> raw;
    raw.reserve(size_t(h) * (size_t(w) * 4 + 1));
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        const unsigned char* row = rgba + size_t(y) * size_t(w) * 4;
        for (int x = 0; x < w; ++x) {
            raw.insert(raw.end(), row + x * 4, row + x * 4 + 3);
            raw.push_back(255);
        }
    }
    std::vector<unsigned char> z = {0x78, 0x01};
    uint32_t a = 1, b = 0;
    for (unsigned char c : raw) {
        a = (a + c) % 65521;
        b = (b + a) % 65521;
    }
    for (size_t at = 0; at < raw.size() || at == 0;) {
        size_t n = std::min<size_t>(65535, raw.size() - at);
        bool last = at + n == raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(static_cast<unsigned char>(n & 0xff));
        z.push_back(static_cast<unsigned char>(n >> 8));
        z.push_back(static_cast<unsigned char>(~n & 0xff));
        z.push_back(static_cast<unsigned char>((~n >> 8) & 0xff));
        z.insert(z.end(), raw.begin() + std::ptrdiff_t(at), raw.begin() + std::ptrdiff_t(at + n));
        at += n;
        if (last) break;
    }
    be32(z, b << 16 | a);
    chunk(f, "IDAT", z);
    chunk(f, "IEND", {});
    return bool(f);
}

}  // namespace viewer
