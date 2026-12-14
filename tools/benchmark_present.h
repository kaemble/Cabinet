// Trial-local Vulkan layer in the proxy DSO. Observe queue calls without adding GPU waits.
#include <vulkan/vk_layer.h>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace
{
template<class Handle> void* dispatch_key(Handle handle)
{
    return *reinterpret_cast<void**>(handle);
}

struct DeviceDispatch
{
    PFN_vkGetDeviceProcAddr get;
    PFN_vkQueuePresentKHR present;
};

std::mutex dispatch_mutex;
std::unordered_map<void*, std::pair<VkInstance, PFN_vkGetInstanceProcAddr>> instances;
std::unordered_map<void*, DeviceDispatch> devices;

template<class Link> Link* layer_info(const void* chain, VkStructureType type)
{
    for (auto* item = (const VkBaseInStructure*)chain; item; item = item->pNext)
    {
        if (item->sType == type)
        {
            auto* link = (Link*)item;
            if (link->function == VK_LAYER_LINK_INFO)
            {
                return link;
            }
        }
    }
    return nullptr;
}

VkResult create_instance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks* alloc, VkInstance* instance)
{
    auto* link = layer_info<VkLayerInstanceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    if (!link)
    {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto get = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(get(nullptr, "vkCreateInstance"));
    auto result = create(info, alloc, instance);
    if (result == VK_SUCCESS)
    {
        std::lock_guard lock(dispatch_mutex);
        instances[dispatch_key(*instance)] = {*instance, get};
    }
    return result;
}

VkResult create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                       const VkAllocationCallbacks* alloc, VkDevice* device)
{
    auto* link = layer_info<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    if (!link)
    {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    VkInstance instance;
    {
        std::lock_guard lock(dispatch_mutex);
        instance = instances.at(dispatch_key(physical)).first;
    }
    auto get = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    auto get_device = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    auto create = reinterpret_cast<PFN_vkCreateDevice>(get(instance, "vkCreateDevice"));
    auto result = create(physical, info, alloc, device);
    if (result == VK_SUCCESS)
    {
        auto present = reinterpret_cast<PFN_vkQueuePresentKHR>(get_device(*device, "vkQueuePresentKHR"));
        std::lock_guard lock(dispatch_mutex);
        devices[dispatch_key(*device)] = {get_device, present};
    }
    return result;
}

VkResult queue_present(VkQueue queue, const VkPresentInfoKHR* info)
{
    PFN_vkQueuePresentKHR present;
    {
        std::lock_guard lock(dispatch_mutex);
        present = devices.at(dispatch_key(queue)).present;
    }
    const auto start = realtime::now();
    auto result = present(queue, info);
    if (realtime::measuring)
    {
        realtime::presents.push_back({start, realtime::now(), result});
    }
    return result;
}

PFN_vkVoidFunction device_proc(VkDevice device, const char* name)
{
    DeviceDispatch dispatch;
    {
        std::lock_guard lock(dispatch_mutex);
        dispatch = devices.at(dispatch_key(device));
    }
    if (dispatch.present && !std::strcmp(name, "vkQueuePresentKHR"))
    {
        return reinterpret_cast<PFN_vkVoidFunction>(queue_present);
    }
    return dispatch.get(device, name);
}

PFN_vkVoidFunction instance_proc(VkInstance instance, const char* name)
{
    if (!std::strcmp(name, "vkCreateInstance"))
    {
        return reinterpret_cast<PFN_vkVoidFunction>(create_instance);
    }
    if (!std::strcmp(name, "vkCreateDevice"))
    {
        return reinterpret_cast<PFN_vkVoidFunction>(create_device);
    }
    if (!std::strcmp(name, "vkGetDeviceProcAddr"))
    {
        return reinterpret_cast<PFN_vkVoidFunction>(device_proc);
    }
    if (!std::strcmp(name, "vkQueuePresentKHR"))
    {
        return reinterpret_cast<PFN_vkVoidFunction>(queue_present);
    }
    if (!instance)
    {
        return nullptr;
    }
    PFN_vkGetInstanceProcAddr get;
    {
        std::lock_guard lock(dispatch_mutex);
        get = instances.at(dispatch_key(instance)).second;
    }
    return get(instance, name);
}
}

extern "C" VkResult vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* version)
{
    version->loaderLayerInterfaceVersion = 2;
    version->pfnGetInstanceProcAddr = instance_proc;
    version->pfnGetDeviceProcAddr = device_proc;
    version->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}
