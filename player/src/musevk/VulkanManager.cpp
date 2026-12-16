// Copyright 2023-2026 Staffan Ulfberg
// This file is licensed under the provisions of the GNU General Public License v3 or later (see gpl-3.0.txt)

#include <cstdint>
#include <algorithm>
#include <limits>
#include <set>
#include <SDL3/SDL.h>
#ifdef __APPLE__
#  include <SDL3/SDL_metal.h>
#else
#  include <SDL3/SDL_vulkan.h>
#endif
#include <vulkan/vulkan.hpp>
#include <format>
#include "VulkanManager.h"
#include "VulkanBuffer.h"

using namespace std;

namespace musevk {
    VulkanManager::VulkanManager(Logger &log)
    : m_log(log),
      m_window(nullptr),
      m_no_sync(false),
      m_graphics_and_compute_queue(nullptr),
      m_present_queue(nullptr) {}

    VulkanManager::~VulkanManager() {
        // Backstop for the exception path; must not throw while unwinding.
        try {
            cleanup();
        } catch (const std::exception &x) {
            m_log.error(eVideo, x.what());
        }
    }

    void VulkanManager::initVulkan(SDL_Window *window, bool no_sync) {
        m_window = window;
        m_no_sync = no_sync;
        createInstance();
        createSurface();
        pickPhysicalDevice();
        createLogicalDevice();
        m_memory_allocator = make_unique<MemoryAllocator>(m_physical_device, m_logical_device);
        createSwapChain();
    }

    void VulkanManager::cleanup() {
        if (!m_instance)
            return; // never initialized, or already cleaned up
        if (m_logical_device) {
            m_logical_device.waitIdle();
            // Everything created on the device must be gone by now.  Memory
            // still sub-allocated means an object outlived the teardown
            // order (a reader, decoder or player object owned above this
            // call): report it here, where it is caused, rather than let the
            // allocator's destructor assert later or the wrappers free memory
            // from a device that no longer exists.
            if (const size_t live = m_memory_allocator ? m_memory_allocator->liveAllocations() : 0)
                m_log.error(eVideo, std::format("VulkanManager::cleanup: {} memory allocations still live at device "
                                                "teardown -- an object created on the device outlives it", live));
            cleanupSwapChain();
            delete m_graphics_and_compute_queue;
            if (m_present_queue != m_graphics_and_compute_queue)
                delete m_present_queue;
            m_graphics_and_compute_queue = nullptr;
            m_present_queue = nullptr;
            m_logical_device.destroy();
            m_logical_device = nullptr;
            // The allocator's blocks belong to the device: with it gone
            // nothing can be freed, so the record goes too (its destructor
            // asserts on leaks, which the message above already named)
            m_memory_allocator.reset();
        }
        m_instance.destroy(m_surface);
        m_surface = nullptr;
#ifdef __APPLE__
        if (m_metal_view) {
            SDL_Metal_DestroyView(m_metal_view);
            m_metal_view = nullptr;
        }
#endif
        if (enableValidationLayers) {
            vk::detail::DispatchLoaderDynamic dynamic_loader(m_instance, vkGetInstanceProcAddr);
            m_instance.destroyDebugUtilsMessengerEXT(m_debug_messenger, nullptr, dynamic_loader);
        }
        m_instance.destroy();
        m_instance = nullptr;
    }

    bool VulkanManager::deviceAlive(const char *who) {
        if (m_logical_device)
            return true;
        if (!m_device_gone_reported.exchange(true))
            m_log.error(eVideo, std::format("{}: the Vulkan device is already destroyed; an object created on it "
                                            "outlives VulkanManager::cleanup() and leaks", who));
        return false;
    }

    void VulkanManager::cleanupSwapChain() {
        m_logical_device.destroy(m_swap_chain);
    }

    void VulkanManager::recreateSwapChain() {
        vkDeviceWaitIdle(m_logical_device);
        cleanupSwapChain();
        createSwapChain();
    }

    bool recreate_swap_chain_next_call = false;

    vk::Image &VulkanManager::acquireNextImage(vk::Semaphore image_available_semaphore) {
        if (recreate_swap_chain_next_call) {
            recreateSwapChain();
            recreate_swap_chain_next_call = false;
        }

        uint32_t image_index;
        vk::Result result;
        do {
            result = m_logical_device.acquireNextImageKHR(m_swap_chain, UINT64_MAX,
                                                          image_available_semaphore, nullptr,
                                                          &image_index);
            if (result == vk::Result::eSuboptimalKHR) {
                m_log.warn(eVideo, "acquireNextImageKHR: eSuboptimalKHR");
                recreate_swap_chain_next_call = true;
            } else if (result == vk::Result::eErrorOutOfDateKHR) {
                m_log.warn(eVideo, "acquireNextImageKHR: eErrorOutOfDateKHR");
                recreateSwapChain();
            } else if (result != vk::Result::eSuccess)
                throw runtime_error("acquireNextImageKHR failed");
        } while (result != vk::Result::eSuccess && result != vk::Result::eSuboptimalKHR);

        return m_swap_chain_images[image_index];
    }

    void VulkanManager::present(vk::Image image) {
        uint32_t image_index;
        for (image_index = 0; image_index < m_swap_chain_images.size(); image_index++)
            if (m_swap_chain_images[image_index] == image)
                break;
        if (image_index == m_swap_chain_images.size())
            throw runtime_error("present called for image not in swap chain");

        vk::PresentInfoKHR presentInfo{};
        vk::Semaphore signalSemaphores[] = {};//render_finished_semaphore};
        presentInfo.waitSemaphoreCount = 0; // 1 TODO!
        presentInfo.pWaitSemaphores = signalSemaphores;
        vk::SwapchainKHR swapChains[] = {m_swap_chain};
        presentInfo.swapchainCount = 1;
        presentInfo.pSwapchains = swapChains;
        presentInfo.pImageIndices = &image_index;
        presentInfo.pResults = nullptr; // Optional

        auto result = m_present_queue->presentKHR(presentInfo);
        if (result == vk::Result::eSuboptimalKHR)
            m_log.warn(eVideo, "presentKHR: eSuboptimalKHR");
        else if (result == vk::Result::eErrorOutOfDateKHR) {
            // Windows reports a resized window here rather than from
            // acquireNextImageKHR, which is where the other platforms surface it.
            // The image is already queued, so rebuild before the next acquire.
            m_log.warn(eVideo, "presentKHR: eErrorOutOfDateKHR");
            recreate_swap_chain_next_call = true;
        } else if (result != vk::Result::eSuccess)
            throw runtime_error("presentKHR failed");
    }

    void VulkanManager::createInstance() {
        if (enableValidationLayers && !checkValidationLayerSupport()) {
            throw runtime_error("validation layers requested, but not available!");
        }

        vk::ApplicationInfo appInfo("Muse Decoder", VK_MAKE_VERSION(1, 0, 0), "No Engine", VK_MAKE_VERSION(1, 0, 0), VK_API_VERSION_1_2);
        vk::InstanceCreateInfo createInfo(c_instance_create_flags, &appInfo);

        // The surface extensions for this window system
#ifdef __APPLE__
        // Apple platforms do not go through SDL_Vulkan, which would dlopen a
        // Vulkan library: the surface is made from the window's Metal layer
        // (createSurface).  tvOS has no library to load -- MoltenVK is linked
        // into the app -- and this way macOS works the same.
        vector<const char *> extensions{VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_METAL_SURFACE_EXTENSION_NAME};
#else
        // VK_KHR_surface plus the platform's: xcb/wayland or win32
        Uint32 sdl_extension_count = 0;
        const char *const *sdl_extensions = SDL_Vulkan_GetInstanceExtensions(&sdl_extension_count);
        if (sdl_extensions == nullptr)
            throw runtime_error(std::format("SDL_Vulkan_GetInstanceExtensions: {}", SDL_GetError()));

        vector<const char *> extensions(sdl_extensions, sdl_extensions + sdl_extension_count);
#endif
        extensions.insert(extensions.cend(), c_instance_extensions.cbegin(), c_instance_extensions.cend());

        auto debugUtilsMessengerCreateInfo = createDebugMessengerCreateInfo();

        if (enableValidationLayers) {
            createInfo.enabledLayerCount = c_validation_layers.size();
            createInfo.ppEnabledLayerNames = c_validation_layers.data();
            extensions.insert(extensions.cend(), c_validation_extensions.cbegin(), c_validation_extensions.cend());
            createInfo.pNext = &debugUtilsMessengerCreateInfo;
        } else {
            createInfo.enabledLayerCount = 0;
        }

        createInfo.enabledExtensionCount = extensions.size();
        createInfo.ppEnabledExtensionNames = extensions.data();

        m_instance = vk::createInstance(createInfo);

        if (enableValidationLayers) {
            vk::detail::DispatchLoaderDynamic dynamic_loader(m_instance, vkGetInstanceProcAddr);
            m_debug_messenger = m_instance.createDebugUtilsMessengerEXT(
                    debugUtilsMessengerCreateInfo, nullptr, dynamic_loader);
        }
    }

    vk::DebugUtilsMessengerCreateInfoEXT VulkanManager::createDebugMessengerCreateInfo() {
        vk::DebugUtilsMessengerCreateInfoEXT createInfo{};
        createInfo.messageSeverity =
                vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose |
                vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo |
                vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning |
                vk::DebugUtilsMessageSeverityFlagBitsEXT::eError;
        createInfo.messageType =
                vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral |
                vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
                vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance;;
        createInfo.pfnUserCallback = &debugCallback;
        createInfo.pUserData = this;
        return createInfo;
    }

    bool VulkanManager::checkValidationLayerSupport() {
        auto available_layers = vk::enumerateInstanceLayerProperties();

        for (const char *layerName: c_validation_layers) {
            bool layerFound = false;
            for (const auto &layerProperties: available_layers) {
                if (strcmp(layerName, layerProperties.layerName) == 0) {
                    layerFound = true;
                    break;
                }
            }
            if (!layerFound)
                return false;
        }
        return true;
    }

    void VulkanManager::createSurface() {
#ifdef __APPLE__
        // VK_EXT_metal_surface on the window's CAMetalLayer (see createInstance)
        m_metal_view = SDL_Metal_CreateView(m_window);
        if (m_metal_view == nullptr)
            throw runtime_error(std::format("SDL_Metal_CreateView: {}", SDL_GetError()));
        auto *layer = static_cast<const CAMetalLayer *>(SDL_Metal_GetLayer(m_metal_view));
        if (layer == nullptr)
            throw runtime_error("SDL_Metal_GetLayer returned no layer");
        vk::MetalSurfaceCreateInfoEXT create_info({}, layer);
        vk::detail::DispatchLoaderDynamic dynamic_loader(m_instance, vkGetInstanceProcAddr);
        m_surface = m_instance.createMetalSurfaceEXT(create_info, nullptr, dynamic_loader);
#else
        VkSurfaceKHR surface;
        if (!SDL_Vulkan_CreateSurface(m_window, static_cast<VkInstance>(m_instance), nullptr, &surface))
            throw runtime_error(std::format("failed to create window surface: {}", SDL_GetError()));
        m_surface = vk::SurfaceKHR(surface);
#endif
    }

    void VulkanManager::pickPhysicalDevice() {
        auto devices = m_instance.enumeratePhysicalDevices();
        bool found = false;
        for (auto &device: devices) {
            auto properties = device.getProperties();
            m_log.debug(eVideo, std::format("Checking device {}", string(properties.deviceName)));
            auto queue_families = isDeviceSuitable(device);
            if (queue_families) {
                found = true;
                m_physical_device = device;
                m_queue_families = queue_families.value();
                m_physical_device_properties = properties;
                m_log.info(eVideo, std::format("Picked device {}", string(properties.deviceName)));
                break;
            }
        }
        if (!found)
            throw runtime_error("failed to find a suitable GPU!");
    }

    VulkanManager::QueueFamilyIndices VulkanManager::findQueueFamilies(vk::PhysicalDevice &device) {
        QueueFamilyIndices indices{};
        auto queueFamilies = device.getQueueFamilyProperties();

        int i = 0;
        for (const auto &queueFamily: queueFamilies) {
            if ((queueFamily.queueFlags & vk::QueueFlagBits::eGraphics) &&
                (queueFamily.queueFlags & vk::QueueFlagBits::eCompute)) {
                indices.graphicsAndComputeFamily = i;
            }
            auto presentSupport = device.getSurfaceSupportKHR(i, m_surface);
            if (presentSupport) {
                indices.presentFamily = i;
            }
            if (indices.isComplete()) {
                break;
            }
            i++;
        }

        return indices;
    }

    optional<VulkanManager::QueueFamilyIndices> VulkanManager::isDeviceSuitable(vk::PhysicalDevice &device) {
        if (!checkDeviceFeaturesSupport(device))
            return nullopt;
        if (!checkDeviceExtensionSupport(device))
            return nullopt;

        QueueFamilyIndices indices = findQueueFamilies(device);
        if (!indices.isComplete())
            return nullopt;

        SwapChainSupportDetails swapChainSupport = querySwapChainSupport(device);
        if (swapChainSupport.formats.empty() || swapChainSupport.presentModes.empty())
            return nullopt;

        return make_optional(indices);
    }

    bool VulkanManager::checkDeviceFeaturesSupport(vk::PhysicalDevice &device) {
        auto features2 = device.getFeatures2<
                vk::PhysicalDeviceFeatures2,
                vk::PhysicalDeviceVulkan11Features,
                vk::PhysicalDeviceVulkan12Features>();

        bool storageBuffer16BitAccess = features2.get<vk::PhysicalDeviceVulkan11Features>().storageBuffer16BitAccess;
        bool uniformAndStorageBuffer8BitAccess = features2.get<vk::PhysicalDeviceVulkan12Features>().uniformAndStorageBuffer8BitAccess;
        bool shaderInt8 = features2.get<vk::PhysicalDeviceVulkan12Features>().shaderInt8;
        bool uniformAndStorageBuffer16BitAccess = features2.get<vk::PhysicalDeviceVulkan11Features>().uniformAndStorageBuffer16BitAccess;
        bool shaderFloat16 = features2.get<vk::PhysicalDeviceVulkan12Features>().shaderFloat16;
        bool shaderInt16 = features2.get<vk::PhysicalDeviceFeatures2>().features.shaderInt16;
        bool storagePushConstant16 = features2.get<vk::PhysicalDeviceVulkan11Features>().storagePushConstant16;

        m_log.debug(eVideo, std::format("device features: storageBuffer16BitAccess: {}, uniformAndStorageBuffer8BitAccess: {}, "
                                        "shaderInt8: {}, "
                                        "uniformAndStorageBuffer16BitAccess: {}, shaderFloat16: {}, shaderInt16: {}, "
                                        "storagePushConstant16: {}",
                                        storageBuffer16BitAccess, uniformAndStorageBuffer16BitAccess,
                                        shaderInt8,
                                        uniformAndStorageBuffer16BitAccess, shaderFloat16, shaderInt16,
                                        storagePushConstant16));

        // EXPERIMENT (pi5-investigation): 16-bit arithmetic is only needed by the muse/ and
        // ntsc/ decode shaders; the RF demodulation shaders are all fp32.  Raspberry Pi's V3D
        // supports 16-bit storage but has no 16-bit ALU, so treat the arithmetic features as
        // optional here to let the demodulation path run on the real GPU.
        if (!(shaderFloat16 && shaderInt16 && shaderInt8))
            m_log.warn(eVideo, "Device lacks 16/8-bit shader arithmetic; decode shaders will not work");

        return storageBuffer16BitAccess && uniformAndStorageBuffer8BitAccess
            && uniformAndStorageBuffer16BitAccess && storagePushConstant16;
    }

    bool VulkanManager::checkDeviceExtensionSupport(vk::PhysicalDevice &device) {
        auto availableExtensions = device.enumerateDeviceExtensionProperties();

        set<string> requiredExtensions(c_device_extensions.begin(), c_device_extensions.end());

        for (const auto &extension: availableExtensions) {
            requiredExtensions.erase(extension.extensionName);
        }

        return requiredExtensions.empty();
    }

    void VulkanManager::createLogicalDevice() {
        vector<vk::DeviceQueueCreateInfo> queueCreateInfos;
        set<uint32_t> uniqueQueueFamilies = {m_queue_families.graphicsAndComputeFamily.value(),
                                             m_queue_families.presentFamily.value()};

        vector<float> queuePriorities = { 1.0f };
        for (uint32_t queueFamily: uniqueQueueFamilies) {
            vk::DeviceQueueCreateInfo queueCreateInfo{};
            queueCreateInfo.queueFamilyIndex = queueFamily;
            queueCreateInfo.queueCount = 1;
            queueCreateInfo.setQueuePriorities(queuePriorities);
            queueCreateInfos.push_back(queueCreateInfo);
        }

        // EXPERIMENT (pi5-investigation): only ask for the 16/8-bit arithmetic features when
        // the device actually has them — enabling an unsupported feature fails device creation.
        auto available = m_physical_device.getFeatures2<
                vk::PhysicalDeviceFeatures2,
                vk::PhysicalDeviceVulkan11Features,
                vk::PhysicalDeviceVulkan12Features>();
        const bool has_float16 = available.get<vk::PhysicalDeviceVulkan12Features>().shaderFloat16;
        const bool has_int8    = available.get<vk::PhysicalDeviceVulkan12Features>().shaderInt8;
        const bool has_int16   = available.get<vk::PhysicalDeviceFeatures2>().features.shaderInt16;

        auto device_vulkan_12_features = vk::PhysicalDeviceVulkan12Features();
        device_vulkan_12_features.uniformAndStorageBuffer8BitAccess = true;
        device_vulkan_12_features.shaderFloat16 = has_float16;
        device_vulkan_12_features.shaderInt8 = has_int8;
        device_vulkan_12_features.pNext = nullptr;

        auto device_vulkan_11_features = vk::PhysicalDeviceVulkan11Features();
        device_vulkan_11_features.storageBuffer16BitAccess = true;
        device_vulkan_11_features.uniformAndStorageBuffer16BitAccess = true;
        device_vulkan_11_features.storagePushConstant16 = true;
        device_vulkan_11_features.pNext = &device_vulkan_12_features;

        auto device_features2 = vk::PhysicalDeviceFeatures2();
        device_features2.pNext = &device_vulkan_11_features;
        device_features2.features.shaderInt16 = has_int16;

        vk::DeviceCreateInfo createInfo{};
        createInfo.setQueueCreateInfos(queueCreateInfos);

        createInfo.pNext = &device_features2;
        createInfo.enabledExtensionCount = static_cast<uint32_t>(c_device_extensions.size());
        createInfo.ppEnabledExtensionNames = c_device_extensions.data();

        m_logical_device = m_physical_device.createDevice(createInfo);
        m_graphics_and_compute_queue = new Queue(m_logical_device.getQueue(m_queue_families.graphicsAndComputeFamily.value(), 0));
        if (m_queue_families.graphicsAndComputeFamily != m_queue_families.presentFamily)
            m_present_queue = new Queue(m_logical_device.getQueue(m_queue_families.presentFamily.value(), 0));
        else
            m_present_queue = m_graphics_and_compute_queue;
    }

    VulkanManager::SwapChainSupportDetails VulkanManager::querySwapChainSupport(vk::PhysicalDevice &device) {
        auto capabilities = device.getSurfaceCapabilitiesKHR(m_surface);
        auto formats = device.getSurfaceFormatsKHR(m_surface);
        auto present_modes = device.getSurfacePresentModesKHR(m_surface);

        return SwapChainSupportDetails{capabilities, formats, present_modes};
    }

    vk::SurfaceFormatKHR
    VulkanManager::chooseSwapSurfaceFormat(const vector<vk::SurfaceFormatKHR> &availableFormats) {
        for (const auto &availableFormat: availableFormats) {
            if (availableFormat.format == vk::Format::eB8G8R8A8Srgb &&
                availableFormat.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear) {
                return availableFormat;
            }
        }

        throw runtime_error("Cannot find suitable swapchain surface format");
    }

    vk::PresentModeKHR
    VulkanManager::chooseSwapPresentMode(const vector<vk::PresentModeKHR> &availablePresentModes) const {
        // With --no-sync we want a present mode that never blocks the decode loop.
        // Immediate is not offered everywhere (e.g. GNOME Wayland without the
        // tearing-control protocol), and requesting an unsupported mode is a spec
        // violation that segfaults in Mesa's Wayland WSI, so fall back to mailbox,
        // which is equally non-blocking.
        if (m_no_sync)
            for (auto preferred : {vk::PresentModeKHR::eImmediate, vk::PresentModeKHR::eMailbox})
                if (find(availablePresentModes.begin(), availablePresentModes.end(), preferred)
                        != availablePresentModes.end())
                    return preferred;
        return vk::PresentModeKHR::eFifo; // the only mode guaranteed to be supported
    }

    vk::Extent2D VulkanManager::chooseSwapExtent(const vk::SurfaceCapabilitiesKHR &capabilities) const {
        if (capabilities.currentExtent.width != numeric_limits<uint32_t>::max()) {
            return capabilities.currentExtent;
        } else {
            int width, height;
            SDL_GetWindowSizeInPixels(m_window, &width, &height);

            vk::Extent2D actualExtent = {
                    static_cast<uint32_t>(width),
                    static_cast<uint32_t>(height)
            };

            actualExtent.width = clamp(actualExtent.width, capabilities.minImageExtent.width,
                                            capabilities.maxImageExtent.width);
            actualExtent.height = clamp(actualExtent.height, capabilities.minImageExtent.height,
                                             capabilities.maxImageExtent.height);

            return actualExtent;
        }
    }

    void VulkanManager::createSwapChain() {
        SwapChainSupportDetails swapChainSupport = querySwapChainSupport(m_physical_device);

        auto surfaceFormat = chooseSwapSurfaceFormat(swapChainSupport.formats);
        auto presentMode = chooseSwapPresentMode(swapChainSupport.presentModes);
        auto extent = chooseSwapExtent(swapChainSupport.capabilities);

        uint32_t imageCount = swapChainSupport.capabilities.minImageCount + 1;
        if (swapChainSupport.capabilities.maxImageCount > 0 &&
            imageCount > swapChainSupport.capabilities.maxImageCount) {
            imageCount = swapChainSupport.capabilities.maxImageCount;
        }
        vk::SwapchainCreateInfoKHR createInfo{};
        createInfo.surface = m_surface;
        createInfo.minImageCount = imageCount;
        createInfo.imageFormat = surfaceFormat.format;
        createInfo.imageColorSpace = surfaceFormat.colorSpace;
        createInfo.imageExtent = extent;
        createInfo.imageArrayLayers = 1;
        createInfo.imageUsage = vk::ImageUsageFlagBits::eTransferDst;

        uint32_t queueFamilyIndices[] = {m_queue_families.graphicsAndComputeFamily.value(), m_queue_families.presentFamily.value()};

        if (m_queue_families.graphicsAndComputeFamily != m_queue_families.presentFamily) {
            createInfo.imageSharingMode = vk::SharingMode::eConcurrent;
            createInfo.queueFamilyIndexCount = 2;
            createInfo.pQueueFamilyIndices = queueFamilyIndices;
        } else {
            createInfo.imageSharingMode = vk::SharingMode::eExclusive;
            createInfo.queueFamilyIndexCount = 0; // Optional
            createInfo.pQueueFamilyIndices = nullptr; // Optional
        }

        createInfo.preTransform = swapChainSupport.capabilities.currentTransform;
        createInfo.compositeAlpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
        createInfo.presentMode = presentMode;
        createInfo.clipped = VK_TRUE;
        createInfo.oldSwapchain = nullptr;

        m_swap_chain = m_logical_device.createSwapchainKHR(createInfo);
        m_swap_chain_images = m_logical_device.getSwapchainImagesKHR(m_swap_chain);

        m_swap_chain_image_format = surfaceFormat.format;
        m_swap_chain_extent = extent;
        m_log.info(eVideo, std::format("Swap chain created with extent {}x{}", extent.width, extent.height));
    }

    VKAPI_ATTR VkBool32 VKAPI_CALL VulkanManager::debugCallback(
            vk::DebugUtilsMessageSeverityFlagBitsEXT message_severity,
            vk::Flags<vk::DebugUtilsMessageTypeFlagBitsEXT> message_type,
            const vk::DebugUtilsMessengerCallbackDataEXT *callback_data,
            void *user_data) {
        return ((VulkanManager *)user_data)->debugCallbackMember(message_severity, message_type, callback_data);
    }

    VKAPI_ATTR VkBool32 VKAPI_CALL VulkanManager::debugCallbackMember(
            vk::DebugUtilsMessageSeverityFlagBitsEXT message_severity,
            vk::Flags<vk::DebugUtilsMessageTypeFlagBitsEXT> message_type,
            const vk::DebugUtilsMessengerCallbackDataEXT* callback_data) {

        auto format_vector = [](const std::vector<std::string>& v) {
            std::string out;
            for (size_t i = 0; i < v.size(); i++) {
                if (i) out += ", ";
                out += v[i];
            }
            return out;
        };

        if (message_severity >= vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning) {
            LogPriority severity;
            switch (message_severity) {
                case vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose:
                    severity = LogPriority::eDebug;
                    break;
                case vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo:
                    severity = LogPriority::eInfo;
                    break;
                case vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning:
                    severity = LogPriority::eWarn;
                    break;
                case vk::DebugUtilsMessageSeverityFlagBitsEXT::eError:
                    severity = LogPriority::eError;
                    break;
                default:
                    throw runtime_error(std::format("Unknown message_severity {}", (int)message_severity));
            }
            vector<string> type_strings;
            if (message_type & vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance)
                type_strings.push_back("performance");
            if (message_type & vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation)
                type_strings.push_back("validation");
            if (message_type & vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral)
                type_strings.push_back("general");
            if (message_type & vk::DebugUtilsMessageTypeFlagBitsEXT::eDeviceAddressBinding)
                type_strings.push_back("device address binding");

            m_log.log(severity, eVideo, std::format("Vulkan validation: ({}) {}", format_vector(type_strings), callback_data->pMessage));
        }

        return VK_FALSE;
    }
}
