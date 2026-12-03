// Builds volk (third_party/volk/volk.c, unmodified) as C++ inside namespace volk, so that its
// global function pointers cannot collide with a Vulkan loader linked by the host application,
// and implements lnv_volk.h on top of it.
// SPDX-License-Identifier: MIT
#define VOLK_NAMESPACE
#include "volk.c"

#include "lnv_volk.h"

#include <mutex>

namespace {

std::mutex g_mutex;   // volk's table loaders read process-wide pointers; serialize every use
bool g_loader_tried = false;
VkResult g_loader_result = VK_ERROR_INITIALIZATION_FAILED;
PFN_vkGetInstanceProcAddr g_loader_gipa = nullptr;

}  // namespace

extern "C" VkResult lnv_volk_load_loader(PFN_vkGetInstanceProcAddr *out)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_loader_tried) {
        g_loader_tried = true;
        g_loader_result = volk::volkInitialize();
        if (g_loader_result == VK_SUCCESS) g_loader_gipa = volk::vkGetInstanceProcAddr;
    }
    *out = g_loader_gipa;
    return g_loader_result;
}

extern "C" void lnv_volk_load_tables(PFN_vkGetInstanceProcAddr get_instance_proc_addr, VkInstance instance, VkDevice device,
                                     struct VolkInstanceTable *instance_table, struct VolkDeviceTable *device_table)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    // volk's loaders resolve through these two globals; point them at this caller's loader for
    // the duration of the call only.
    PFN_vkGetInstanceProcAddr saved_gipa = volk::vkGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr saved_gdpa = volk::vkGetDeviceProcAddr;
    volk::vkGetInstanceProcAddr = get_instance_proc_addr;
    volk::vkGetDeviceProcAddr =
        reinterpret_cast<PFN_vkGetDeviceProcAddr>(get_instance_proc_addr(instance, "vkGetDeviceProcAddr"));
    if (instance_table != nullptr) {
        volk::volkLoadInstanceTable(reinterpret_cast<volk::VolkInstanceTable *>(instance_table), instance);
    }
    if (device_table != nullptr && device != VK_NULL_HANDLE) {
        volk::volkLoadDeviceTable(reinterpret_cast<volk::VolkDeviceTable *>(device_table), device);
    }
    volk::vkGetInstanceProcAddr = saved_gipa;
    volk::vkGetDeviceProcAddr = saved_gdpa;
}
