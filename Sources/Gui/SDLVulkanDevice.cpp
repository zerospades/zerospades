/*
 Copyright (c) 2013 Fran6nd

 This file is part of ZeroSpades, a fork of OpenSpades.

 OpenSpades is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 OpenSpades is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with OpenSpades.  If not, see <http://www.gnu.org/licenses/>.

 */

#include <ZeroSpades.h>

#if USE_VULKAN

#include "SDLVulkanDevice.h"
#include <Core/Debug.h>
#include <Core/Exception.h>
#include <Core/Settings.h>
#include <algorithm>
#include <set>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <SDL2/SDL_vulkan.h>

SPADES_SETTING(r_multisamples);
SPADES_SETTING(r_vsync);

#if defined(__APPLE__)
// MoltenVK global-configuration API (argument buffers off; MTLHeap off on Intel).
// vkGetMoltenVKConfigurationMVK lives in the private API header;
// vkSetMoltenVKConfigurationMVK is in the (still functional) deprecated header.
#include <MoltenVK/mvk_private_api.h>
#include <MoltenVK/mvk_deprecated_api.h>
#endif

namespace spades {
	namespace gui {

		static const int MAX_FRAMES_IN_FLIGHT = draw::MaxFramesInFlight;

		// Validation layers are on by default in debug builds, and can be turned
		// on in any build by setting ZS_VULKAN_VALIDATION=1. Note that the layers
		// are injected by the Vulkan *loader*: they cannot load when MoltenVK is
		// linked directly, so this also needs a build configured with
		// -DZS_VULKAN_USE_LOADER=ON.
		static bool DetermineValidationLayersEnabled() {
#ifndef NDEBUG
			return true;
#else
			const char* env = std::getenv("ZS_VULKAN_VALIDATION");
			return env && env[0] && env[0] != '0';
#endif
		}

		static const bool enableValidationLayers = DetermineValidationLayersEnabled();

		static const std::vector<const char*> validationLayers = {
			"VK_LAYER_KHRONOS_validation"
		};

		// `r_vsync` as GL's swap interval reads it (SDLRunner): 0 never waits for
		// the vertical blank, anything else waits unless the frame is late
		static int GetVsyncSetting() {
			const int vsync = r_vsync;
			return vsync != 0 ? 1 : 0;
		}

		// The present mode for `vsync` among those the surface offers: with vsync,
		// the relaxed kind, which shows a late frame at once rather than holding it
		// to the next vertical blank and halving the frame rate, as GL prefers
		// adaptive vsync. FIFO is the only one every surface has, so it is what any
		// choice falls back to.
		static VkPresentModeKHR ChoosePresentMode(const std::vector<VkPresentModeKHR>& modes,
		                                          int vsync) {
			auto offered = [&](VkPresentModeKHR mode) {
				return std::find(modes.begin(), modes.end(), mode) != modes.end();
			};
			if (vsync != 0) {
				if (offered(VK_PRESENT_MODE_FIFO_RELAXED_KHR))
					return VK_PRESENT_MODE_FIFO_RELAXED_KHR;
				return VK_PRESENT_MODE_FIFO_KHR;
			}
			// Without vsync GL tears rather than waits; mailbox at least does not
			// wait where the surface cannot tear
			if (offered(VK_PRESENT_MODE_IMMEDIATE_KHR))
				return VK_PRESENT_MODE_IMMEDIATE_KHR;
			if (offered(VK_PRESENT_MODE_MAILBOX_KHR))
				return VK_PRESENT_MODE_MAILBOX_KHR;
			return VK_PRESENT_MODE_FIFO_KHR;
		}

		// Debug callback for validation layers
		static VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
			VkDebugUtilsMessageSeverityFlagBitsEXT,
			VkDebugUtilsMessageTypeFlagsEXT,
			const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
			void*) {
			SPLog("[Vulkan] %s", pCallbackData->pMessage);
			return VK_FALSE;
		}

		// What the validation layers report to the log: warnings and errors, of
		// every kind. The same description serves the messenger kept for the
		// device's life and the one covering the instance's own creation and
		// destruction.
		static VkDebugUtilsMessengerCreateInfoEXT MakeDebugMessengerCreateInfo() {
			VkDebugUtilsMessengerCreateInfoEXT createInfo{};
			createInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
			createInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
			                             VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
			createInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
			                         VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
			                         VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
			createInfo.pfnUserCallback = debugCallback;
			return createInfo;
		}

		const std::vector<const char*>& SDLVulkanDevice::GetRequiredDeviceExtensions() {
			// The scene is drawn through a viewport of negative height, so that it
			// comes out the way up GL's does; Vulkan 1.0 allows that only with
			// VK_KHR_maintenance1.
			static const std::vector<const char*> extensions = {
				VK_KHR_SWAPCHAIN_EXTENSION_NAME,
				VK_KHR_MAINTENANCE1_EXTENSION_NAME
			};
			return extensions;
		}

		bool SDLVulkanDevice::HasRequiredDeviceExtensions(VkPhysicalDevice physicalDevice) {
			uint32_t count = 0;
			vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, nullptr);
			std::vector<VkExtensionProperties> available(count);
			if (count > 0)
				vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count,
				                                     available.data());

			const std::vector<const char*>& required = GetRequiredDeviceExtensions();
			std::set<std::string> missing(required.begin(), required.end());
			for (const VkExtensionProperties& extension : available)
				missing.erase(extension.extensionName);
			return missing.empty();
		}

		SDLVulkanDevice::SDLVulkanDevice(SDL_Window* wnd)
		: window(wnd),
		  instance(VK_NULL_HANDLE),
		  surface(VK_NULL_HANDLE),
		  physicalDevice(VK_NULL_HANDLE),
		  device(VK_NULL_HANDLE),
		  graphicsQueue(VK_NULL_HANDLE),
		  presentQueue(VK_NULL_HANDLE),
		  swapchain(VK_NULL_HANDLE),
		  commandPool(VK_NULL_HANDLE),
		  currentFrame(0),
		  allocator(VK_NULL_HANDLE),
		  dedicatedAllocEnabled(false),
		  bindMemory2Enabled(false) {
			SPADES_MARK_FUNCTION();

			SDL_GetWindowSize(window, &w, &h);
			SPLog("Initializing Vulkan device (window size: %dx%d)", w, h);

			try {
				CreateInstance();
				SetupDebugMessenger();
				CreateSurface();
				PickPhysicalDevice();
				ResolveSampleCount();
				CreateLogicalDevice();
				CreateAllocator();
				CreateSwapchain();
				CreateImageViews();
				CreateCommandPool();
				CreateSyncObjects();

				SPLog("Vulkan device initialized successfully");
			} catch (...) {
				// The destructor does not run for an object whose constructor
				// threw: what was made so far is destroyed here.
				Destroy();
				throw;
			}
		}

		SDLVulkanDevice::~SDLVulkanDevice() {
			SPADES_MARK_FUNCTION();
			Destroy();
			SPLog("Vulkan device destroyed");
		}

		void SDLVulkanDevice::Destroy() {
			if (device != VK_NULL_HANDLE) {
				vkDeviceWaitIdle(device);

				// Cleanup per-frame sync objects. renderFinished semaphores are
				// per swapchain image and destroyed by CleanupSwapchain below.
				for (VkSemaphore semaphore : imageAvailableSemaphores) {
					if (semaphore != VK_NULL_HANDLE)
						vkDestroySemaphore(device, semaphore, nullptr);
				}
				for (VkFence fence : inFlightFences) {
					if (fence != VK_NULL_HANDLE)
						vkDestroyFence(device, fence, nullptr);
				}
				imageAvailableSemaphores.clear();
				inFlightFences.clear();

				if (commandPool != VK_NULL_HANDLE)
					vkDestroyCommandPool(device, commandPool, nullptr);

				CleanupSwapchain();

				if (allocator != VK_NULL_HANDLE) {
					vmaDestroyAllocator(allocator);
					allocator = VK_NULL_HANDLE;
				}

				vkDestroyDevice(device, nullptr);
				device = VK_NULL_HANDLE;
			}

			if (surface != VK_NULL_HANDLE && instance != VK_NULL_HANDLE)
				vkDestroySurfaceKHR(instance, surface, nullptr);
			surface = VK_NULL_HANDLE;

			if (debugMessenger != VK_NULL_HANDLE) {
				auto func = (PFN_vkDestroyDebugUtilsMessengerEXT)
					vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT");
				if (func != nullptr) {
					func(instance, debugMessenger, nullptr);
				}
			}

			debugMessenger = VK_NULL_HANDLE;

			if (instance != VK_NULL_HANDLE)
				vkDestroyInstance(instance, nullptr);
			instance = VK_NULL_HANDLE;
		}

		void SDLVulkanDevice::CreateInstance() {
			SPADES_MARK_FUNCTION();

#if defined(__APPLE__)
			// MoltenVK settings, made before the instance is created: the
			// MVK_CONFIG_* env vars are read only once, when MoltenVK first
			// initializes its global config, and the startup-screen capability
			// probe already created and destroyed a VkInstance before we get
			// here, so setenv() would be too late. Mutating the global config
			// directly works because each new VkInstance snapshots it, and the
			// instance we create just below picks up the override.
			{
				MVKConfiguration mvkConfig{};
				size_t configSize = sizeof(mvkConfig);
				VkResult cfgRes =
				    vkGetMoltenVKConfigurationMVK(VK_NULL_HANDLE, &mvkConfig, &configSize);
				if (cfgRes == VK_SUCCESS || cfgRes == VK_INCOMPLETE) {
					// Descriptors bound discretely, not through Metal argument
					// buffers. A texture reached only through an argument buffer
					// is not one Metal tracks: a render pass sampling an image the
					// pass before it rendered then does not wait for that pass,
					// whatever the render passes' dependencies say. The post
					// filters are chains of exactly such passes; the auto-exposure
					// one read a level of its downsampling half written, a NaN
					// now and then, and the scene brightened and darkened in turn
					// as the exposure fell to its minimum and recovered.
					//
					// Intel Macs need it besides: their Metal requires 256-byte
					// constant-buffer offset alignment, and MoltenVK's argument
					// buffers sub-allocate descriptor buffers at 16-byte offsets,
					// so descriptors were read from wrong offsets there.
					mvkConfig.useMetalArgumentBuffers = VK_FALSE;
#if defined(__x86_64__)
					// MoltenVK 1.4 defaults useMTLHeap to WHERE_SAFE, which on any
					// non-AMD GPU means "always use MTLHeapTypePlacement". Intel Macs
					// (HD 5000 / Iris Pro, Haswell) report GPU Family Mac 2 yet their
					// Metal driver rejects placement heaps, so vkAllocateMemory aborts
					// hard inside the driver ("Placement heap type is not supported").
					// Forcing NEVER routes allocations to plain MTLBuffer/MTLTexture and
					// avoids the crash; the lost memory-aliasing optimization is
					// irrelevant for this workload. Scoped to the x86_64 (Intel) build
					// only — the Apple Silicon build keeps heaps, where they are safe.
					mvkConfig.useMTLHeap = MVK_CONFIG_USE_MTLHEAP_NEVER;
#endif
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
					vkSetMoltenVKConfigurationMVK(VK_NULL_HANDLE, &mvkConfig, &configSize);
#pragma clang diagnostic pop
				}
			}
#endif

			VkApplicationInfo appInfo{};
			appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
			appInfo.pApplicationName = "OpenSpades";
			appInfo.applicationVersion = VK_MAKE_VERSION(0, 1, 5);
			appInfo.pEngineName = "OpenSpades";
			appInfo.engineVersion = VK_MAKE_VERSION(0, 1, 5);
			appInfo.apiVersion = VK_API_VERSION_1_0;

			// Get required SDL extensions
			unsigned int sdlExtensionCount = 0;
			if (!SDL_Vulkan_GetInstanceExtensions(window, &sdlExtensionCount, nullptr)) {
				SPRaise("Failed to get SDL Vulkan extensions count: %s", SDL_GetError());
			}

			std::vector<const char*> extensions(sdlExtensionCount);
			if (!SDL_Vulkan_GetInstanceExtensions(window, &sdlExtensionCount, extensions.data())) {
				SPRaise("Failed to get SDL Vulkan extensions: %s", SDL_GetError());
			}

			// Add debug extension and check validation layer availability if validation layers are enabled
			validationEnabled = enableValidationLayers;
			if (validationEnabled) {
				// Check available instance layers
				uint32_t availableLayerCount = 0;
				vkEnumerateInstanceLayerProperties(&availableLayerCount, nullptr);
				std::vector<VkLayerProperties> availableLayers(availableLayerCount);
				if (availableLayerCount > 0) {
					vkEnumerateInstanceLayerProperties(&availableLayerCount, availableLayers.data());
				}

				for (const char* layerName : validationLayers) {
					bool found = false;
					for (const auto& layerProps : availableLayers) {
						if (strcmp(layerName, layerProps.layerName) == 0) {
							found = true;
							break;
						}
					}
					if (!found) {
						SPLog("Warning: Requested validation layer '%s' not available; disabling validation layers", layerName);
						validationEnabled = false;
						break;
					}
				}

				if (validationEnabled) {
					extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
				}
			}

			// MoltenVK is a "portability" implementation rather than a fully
			// conformant one. When the application talks to it directly this is
			// invisible, but behind the Vulkan loader (loader 1.3.216 and newer)
			// portability drivers are hidden unless the application opts in, and
			// vkCreateInstance fails with VK_ERROR_INCOMPATIBLE_DRIVER. Opt in
			// when the loader advertises the extension; a direct MoltenVK link
			// does not advertise it, so this is a no-op there.
			//
			// A portability device's VK_KHR_portability_subset depends on
			// VK_KHR_get_physical_device_properties2, so that is enabled wherever
			// it is offered too.
			VkInstanceCreateFlags instanceFlags = 0;
			{
				uint32_t extCount = 0;
				vkEnumerateInstanceExtensionProperties(nullptr, &extCount, nullptr);
				std::vector<VkExtensionProperties> available(extCount);
				if (extCount > 0)
					vkEnumerateInstanceExtensionProperties(nullptr, &extCount, available.data());

				for (const auto& ext : available) {
					if (strcmp(ext.extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0) {
						extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
						instanceFlags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
						SPLog("Enabling portability enumeration (running behind the Vulkan loader)");
					} else if (strcmp(ext.extensionName,
					                  VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) == 0) {
						extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
					}
				}
			}

			VkInstanceCreateInfo createInfo{};
			createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
			createInfo.flags = instanceFlags;
			createInfo.pApplicationInfo = &appInfo;
			createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
			createInfo.ppEnabledExtensionNames = extensions.data();

			// Enable the validation layers, if asked for and available, with a
			// messenger covering the instance's own creation and destruction
			VkDebugUtilsMessengerCreateInfoEXT debugCreateInfo = MakeDebugMessengerCreateInfo();
			if (validationEnabled) {
				createInfo.enabledLayerCount = static_cast<uint32_t>(validationLayers.size());
				createInfo.ppEnabledLayerNames = validationLayers.data();
				createInfo.pNext = &debugCreateInfo;
			} else {
				createInfo.enabledLayerCount = 0;
				createInfo.pNext = nullptr;
			}


			VkResult result = vkCreateInstance(&createInfo, nullptr, &instance);
			if (result != VK_SUCCESS) {
				SPRaise("Failed to create Vulkan instance (error code: %d)", result);
			}

			SPLog("Vulkan instance created");
		}

		void SDLVulkanDevice::SetupDebugMessenger() {
			if (!validationEnabled) return;

			VkDebugUtilsMessengerCreateInfoEXT createInfo = MakeDebugMessengerCreateInfo();

			auto func = (PFN_vkCreateDebugUtilsMessengerEXT)
				vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT");

			if (func != nullptr) {
				VkResult result = func(instance, &createInfo, nullptr, &debugMessenger);
				if (result != VK_SUCCESS) {
					SPLog("Warning: Failed to set up debug messenger (error code: %d)", result);
				} else {
					SPLog("Vulkan debug messenger created");
				}
			}
		}

		void SDLVulkanDevice::CreateSurface() {
			if (!SDL_Vulkan_CreateSurface(window, instance, &surface)) {
				SPRaise("Failed to create Vulkan surface: %s", SDL_GetError());
			}
			SPLog("Vulkan surface created");
		}

		void SDLVulkanDevice::PickPhysicalDevice() {
			uint32_t deviceCount = 0;
			vkEnumeratePhysicalDevices(instance, &deviceCount, nullptr);

			if (deviceCount == 0) {
				SPRaise("Failed to find GPUs with Vulkan support");
			}

			std::vector<VkPhysicalDevice> devices(deviceCount);
			vkEnumeratePhysicalDevices(instance, &deviceCount, devices.data());

			// For now, just pick the first suitable device
			// TODO: Implement device scoring to pick the best GPU
			for (const auto& dev : devices) {
				VkPhysicalDeviceProperties properties;
				vkGetPhysicalDeviceProperties(dev, &properties);

				// Check if device supports required queue families
				uint32_t queueFamilyCount = 0;
				vkGetPhysicalDeviceQueueFamilyProperties(dev, &queueFamilyCount, nullptr);

				std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
				vkGetPhysicalDeviceQueueFamilyProperties(dev, &queueFamilyCount, queueFamilies.data());

				bool foundGraphics = false;
				bool foundPresent = false;

				for (uint32_t i = 0; i < queueFamilies.size(); i++) {
					if (queueFamilies[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
						graphicsQueueFamily = i;
						foundGraphics = true;
					}

					VkBool32 presentSupport = false;
					vkGetPhysicalDeviceSurfaceSupportKHR(dev, i, surface, &presentSupport);
					if (presentSupport) {
						presentQueueFamily = i;
						foundPresent = true;
					}

					if (foundGraphics && foundPresent) break;
				}

				if (foundGraphics && foundPresent && HasRequiredDeviceExtensions(dev)) {
					physicalDevice = dev;
					SPLog("Selected GPU: %s", properties.deviceName);
					break;
				}
			}

			if (physicalDevice == VK_NULL_HANDLE) {
				SPRaise("Failed to find a suitable GPU");
			}
		}

		void SDLVulkanDevice::ResolveSampleCount() {
			SPADES_MARK_FUNCTION();

			// Highest sample count the device supports for all the scene pass does
			// with one count: colour, depth and stencil attachments, which the
			// resolve and depth passes then sample (`sampler2DMS`), so the masks
			// are intersected.
			VkPhysicalDeviceProperties props;
			vkGetPhysicalDeviceProperties(physicalDevice, &props);
			VkSampleCountFlags counts = props.limits.framebufferColorSampleCounts &
			                            props.limits.framebufferDepthSampleCounts &
			                            props.limits.framebufferStencilSampleCounts &
			                            props.limits.sampledImageColorSampleCounts &
			                            props.limits.sampledImageIntegerSampleCounts &
			                            props.limits.sampledImageDepthSampleCounts &
			                            props.limits.sampledImageStencilSampleCounts;

			if (counts & VK_SAMPLE_COUNT_8_BIT)      maxUsableSampleCount = VK_SAMPLE_COUNT_8_BIT;
			else if (counts & VK_SAMPLE_COUNT_4_BIT) maxUsableSampleCount = VK_SAMPLE_COUNT_4_BIT;
			else if (counts & VK_SAMPLE_COUNT_2_BIT) maxUsableSampleCount = VK_SAMPLE_COUNT_2_BIT;
			else                                     maxUsableSampleCount = VK_SAMPLE_COUNT_1_BIT;

			// Map the requested r_multisamples (0/1 = off, 2/4/8 = MSAA) to a sample
			// flag, rounding down to a power of two, then clamp to what the hardware
			// can actually use. An unsupported request (e.g. 8x on a 4x device)
			// silently drops to the highest supported level rather than failing.
			int requested = (int)r_multisamples;
			VkSampleCountFlagBits desired;
			if (requested >= 8)      desired = VK_SAMPLE_COUNT_8_BIT;
			else if (requested >= 4) desired = VK_SAMPLE_COUNT_4_BIT;
			else if (requested >= 2) desired = VK_SAMPLE_COUNT_2_BIT;
			else                     desired = VK_SAMPLE_COUNT_1_BIT;

			// The highest supported count within the request: a device need not
			// support every count below its highest.
			sampleCount = VK_SAMPLE_COUNT_1_BIT;
			for (uint32_t bit = desired; bit > VK_SAMPLE_COUNT_1_BIT; bit >>= 1) {
				if (counts & bit) {
					sampleCount = static_cast<VkSampleCountFlagBits>(bit);
					break;
				}
			}

			if (sampleCount != desired) {
				SPLog("MSAA: requested %dx clamped to %ux (device max %ux)",
				      requested, (unsigned)sampleCount, (unsigned)maxUsableSampleCount);
			} else if (sampleCount > VK_SAMPLE_COUNT_1_BIT) {
				SPLog("MSAA: using %ux", (unsigned)sampleCount);
			} else {
				SPLog("MSAA: disabled");
			}

			// What the renderer uses that a device need not offer. Nearly all do,
			// so this only says why, in the log, should one of them fail or show
			// wrong: nothing falls back yet.
			struct FormatUse {
				VkFormat format;
				VkFormatFeatureFlags features;
				const char* what;
			};
			const VkFormatFeatureFlags filtered = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
			                                      VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
			const FormatUse formatUses[] = {
			  {VK_FORMAT_R32G32_SFLOAT, filtered, "the ambient shadows (R32G32_SFLOAT, filtered)"},
			  {VK_FORMAT_A2R10G10B10_UNORM_PACK32, filtered,
			   "the radiosity (A2R10G10B10_UNORM, filtered)"},
			  {VK_FORMAT_D32_SFLOAT,
			   VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT,
			   "the model shadows and the model previews (D32_SFLOAT depth)"},
			};
			for (const FormatUse& use : formatUses) {
				VkFormatProperties formatProps;
				vkGetPhysicalDeviceFormatProperties(physicalDevice, use.format, &formatProps);
				if ((formatProps.optimalTilingFeatures & use.features) != use.features)
					SPLog("Warning: this device lacks a format the Vulkan renderer uses for %s",
					      use.what);
			}
			if (props.limits.maxImageDimension3D < 512)
				SPLog("Warning: this device's 3D images end at %u texels a side, short of the "
				      "512 the Vulkan renderer's map volumes need",
				      props.limits.maxImageDimension3D);
		}

		void SDLVulkanDevice::CreateLogicalDevice() {
			std::vector<VkDeviceQueueCreateInfo> queueCreateInfos;
			std::set<uint32_t> uniqueQueueFamilies = {graphicsQueueFamily, presentQueueFamily};

			float queuePriority = 1.0f;
			for (uint32_t queueFamily : uniqueQueueFamilies) {
				VkDeviceQueueCreateInfo queueCreateInfo{};
				queueCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
				queueCreateInfo.queueFamilyIndex = queueFamily;
				queueCreateInfo.queueCount = 1;
				queueCreateInfo.pQueuePriorities = &queuePriority;
				queueCreateInfos.push_back(queueCreateInfo);
			}

			// Query supported features before enabling them
			VkPhysicalDeviceFeatures supportedFeatures{};
			vkGetPhysicalDeviceFeatures(physicalDevice, &supportedFeatures);

			VkPhysicalDeviceFeatures deviceFeatures{};
			// Only enable features that the physical device reports as supported.
			// Each flag is also stored on the device so renderers can probe it
			// later via Has*() and degrade gracefully when missing.
			samplerAnisotropySupported = supportedFeatures.samplerAnisotropy == VK_TRUE;
			if (samplerAnisotropySupported) {
				deviceFeatures.samplerAnisotropy = VK_TRUE;
				VkPhysicalDeviceProperties properties;
				vkGetPhysicalDeviceProperties(physicalDevice, &properties);
				maxSamplerAnisotropy = std::max(properties.limits.maxSamplerAnisotropy, 1.0F);
			} else {
				SPLog("Warning: Anisotropic filtering not supported on this device");
			}
			sampleRateShadingSupported = supportedFeatures.sampleRateShading == VK_TRUE;
			if (sampleRateShadingSupported) {
				deviceFeatures.sampleRateShading = VK_TRUE;
			} else {
				SPLog("Warning: Sample rate shading not supported on this device");
			}
			fillModeNonSolidSupported = supportedFeatures.fillModeNonSolid == VK_TRUE;
			if (fillModeNonSolidSupported) {
				deviceFeatures.fillModeNonSolid = VK_TRUE;
			} else {
				SPLog("Warning: fillModeNonSolid not supported - wireframe outlines unavailable");
			}
			wideLinesSupported = supportedFeatures.wideLines == VK_TRUE;
			if (wideLinesSupported) {
				deviceFeatures.wideLines = VK_TRUE;
			} else {
				SPLog("Warning: wideLines not supported - line outlines limited to 1px");
			}
			geometryShaderSupported = supportedFeatures.geometryShader == VK_TRUE;
			if (geometryShaderSupported) {
				deviceFeatures.geometryShader = VK_TRUE;
			} else {
				SPLog("Warning: geometryShader not supported - geom-shader paths disabled");
			}

			VkDeviceCreateInfo createInfo{};
			createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
			createInfo.queueCreateInfoCount = static_cast<uint32_t>(queueCreateInfos.size());
			createInfo.pQueueCreateInfos = queueCreateInfos.data();
			createInfo.pEnabledFeatures = &deviceFeatures;

			// Device extensions: the required ones, checked when the device was
			// picked, then the optional ones it has
			std::vector<const char*> extensions = GetRequiredDeviceExtensions();

			// Probe and enable optional extensions: those VMA makes use of, and
			// VK_KHR_portability_subset, which a device that is not fully
			// conformant (MoltenVK) advertises and must then have enabled.
			// VK_KHR_dedicated_allocation requires VK_KHR_get_memory_requirements2.
			{
				uint32_t extCount = 0;
				vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extCount, nullptr);
				std::vector<VkExtensionProperties> availExts(extCount);
				if (extCount > 0)
					vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extCount, availExts.data());

				bool hasGetMemReq2 = false;
				bool hasDedicatedAlloc = false;
				bool hasBindMemory2 = false;
				bool hasPortabilitySubset = false;
				for (const auto& ext : availExts) {
					if (strcmp(ext.extensionName, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME) == 0)
						hasGetMemReq2 = true;
					if (strcmp(ext.extensionName, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME) == 0)
						hasDedicatedAlloc = true;
					if (strcmp(ext.extensionName, VK_KHR_BIND_MEMORY_2_EXTENSION_NAME) == 0)
						hasBindMemory2 = true;
					if (strcmp(ext.extensionName, "VK_KHR_portability_subset") == 0)
						hasPortabilitySubset = true;
				}

				if (hasPortabilitySubset)
					extensions.push_back("VK_KHR_portability_subset");

				if (hasGetMemReq2 && hasDedicatedAlloc) {
					extensions.push_back(VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME);
					extensions.push_back(VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME);
					dedicatedAllocEnabled = true;
				}
				if (hasBindMemory2) {
					extensions.push_back(VK_KHR_BIND_MEMORY_2_EXTENSION_NAME);
					bindMemory2Enabled = true;
				}
			}

			createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
			createInfo.ppEnabledExtensionNames = extensions.data();
			// No device layers: they are deprecated, and the instance's layers
			// apply to every device made from it.

			VkResult result = vkCreateDevice(physicalDevice, &createInfo, nullptr, &device);
			if (result != VK_SUCCESS) {
				SPRaise("Failed to create logical device (error code: %d)", result);
			}

			vkGetDeviceQueue(device, graphicsQueueFamily, 0, &graphicsQueue);
			vkGetDeviceQueue(device, presentQueueFamily, 0, &presentQueue);

			SPLog("Vulkan logical device created");
		}

		void SDLVulkanDevice::CreateAllocator() {
			SPADES_MARK_FUNCTION();

			VmaVulkanFunctions vkFuncs = {};
			vkFuncs.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
			vkFuncs.vkGetDeviceProcAddr   = vkGetDeviceProcAddr;

			// Use the extension enablement flags recorded by CreateLogicalDevice.
			VmaAllocatorCreateFlags allocatorFlags = 0;
			if (dedicatedAllocEnabled) allocatorFlags |= VMA_ALLOCATOR_CREATE_KHR_DEDICATED_ALLOCATION_BIT;
			if (bindMemory2Enabled)    allocatorFlags |= VMA_ALLOCATOR_CREATE_KHR_BIND_MEMORY2_BIT;

			VmaAllocatorCreateInfo allocatorInfo = {};
			allocatorInfo.flags            = allocatorFlags;
			allocatorInfo.physicalDevice   = physicalDevice;
			allocatorInfo.device           = device;
			allocatorInfo.instance         = instance;
			allocatorInfo.vulkanApiVersion = VK_API_VERSION_1_0;
			allocatorInfo.pVulkanFunctions = &vkFuncs;

			VkResult result = vmaCreateAllocator(&allocatorInfo, &allocator);
			if (result != VK_SUCCESS) {
				SPRaise("Failed to create VMA allocator (error code: %d)", result);
			}
			SPLog("VMA allocator created (flags: 0x%x)", allocatorFlags);
		}

		VkExtent2D
		SDLVulkanDevice::ChooseSwapchainExtent(const VkSurfaceCapabilitiesKHR& capabilities) const {
			// Most surfaces state their extent, which is 0x0 while minimised. The
			// others leave it to the swapchain: the window's size in pixels, which
			// SDL reports as its drawable size, clamped to what the surface allows.
			if (capabilities.currentExtent.width != UINT32_MAX)
				return capabilities.currentExtent;

			int width = 0, height = 0;
			SDL_Vulkan_GetDrawableSize(window, &width, &height);
			if (width <= 0 || height <= 0)
				return VkExtent2D{0, 0};
			VkExtent2D extent{static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
			extent.width = std::max(capabilities.minImageExtent.width,
			                        std::min(capabilities.maxImageExtent.width, extent.width));
			extent.height = std::max(capabilities.minImageExtent.height,
			                         std::min(capabilities.maxImageExtent.height, extent.height));
			return extent;
		}

		void SDLVulkanDevice::CreateSwapchain(VkSwapchainKHR oldSwapchain) {
			// Query swapchain support
			VkSurfaceCapabilitiesKHR capabilities;
			VkResult capsResult =
			  vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface, &capabilities);
			if (capsResult != VK_SUCCESS)
				SPRaise("Failed to query the surface's capabilities (error code: %d)", capsResult);

			const VkExtent2D extent = ChooseSwapchainExtent(capabilities);
			if (extent.width == 0 || extent.height == 0) {
				// Callers past the first check the surface has an area first
				// (PrepareSwapchain); the first one is the window just created.
				SPRaise("Cannot create a swapchain for a surface without area");
			}

			uint32_t formatCount;
			vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &formatCount, nullptr);
			std::vector<VkSurfaceFormatKHR> formats(formatCount);
			vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &formatCount, formats.data());

			uint32_t presentModeCount;
			vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice, surface, &presentModeCount, nullptr);
			std::vector<VkPresentModeKHR> presentModes(presentModeCount);
			vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice, surface, &presentModeCount,
				presentModes.data());

			// Choose the surface format: an 8-bit sRGB one, which encodes the
			// linear scene as it is blitted in, BGRA first. Failing that an 8-bit
			// one, so that a screenshot still reads four bytes a pixel.
			if (formats.empty())
				SPRaise("The surface offers no format to present in");
			static const VkFormat preferredFormats[] = {
			  VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_UNORM,
			  VK_FORMAT_R8G8B8A8_UNORM};
			VkSurfaceFormatKHR surfaceFormat = formats[0];
			bool formatFound = false;
			for (VkFormat preferred : preferredFormats) {
				for (const auto& availableFormat : formats) {
					if (availableFormat.format == preferred &&
					    availableFormat.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
						surfaceFormat = availableFormat;
						formatFound = true;
						break;
					}
				}
				if (formatFound)
					break;
			}
			if (!formatFound)
				SPLog("Warning: the surface offers no 8-bit RGBA format; presenting in format %d",
				      (int)surfaceFormat.format);

			// Waiting for the vertical blank or not, as `r_vsync` asks
			presentVsync = GetVsyncSetting();
			presentMode = ChoosePresentMode(presentModes, presentVsync);

			swapchainExtent = extent;

			// Request one more image than the minimum to avoid waiting
			uint32_t imageCount = capabilities.minImageCount + 1;
			if (capabilities.maxImageCount > 0 && imageCount > capabilities.maxImageCount) {
				imageCount = capabilities.maxImageCount;
			}

			VkSwapchainCreateInfoKHR createInfo{};
			createInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
			createInfo.surface = surface;
			createInfo.minImageCount = imageCount;
			createInfo.imageFormat = surfaceFormat.format;
			createInfo.imageColorSpace = surfaceFormat.colorSpace;
			createInfo.imageExtent = swapchainExtent;
			createInfo.imageArrayLayers = 1;
			// TRANSFER_DST is required because the renderer presents by blitting
			// the final post-process image into the swapchain image
			// (vkCmdBlitImage in VulkanRenderer::Flip), not by rendering into it
			// directly. Without this bit that blit is undefined behaviour, which
			// validation reports as "dstImage ... requires
			// VK_IMAGE_USAGE_TRANSFER_DST_BIT".
			createInfo.imageUsage =
				VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

			// Without it there is no valid way for this renderer to present.
			if ((capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0) {
				SPRaise("The surface does not let its images be blitted to "
				        "(no TRANSFER_DST usage), which the Vulkan renderer presents by");
			}

			// A screenshot reads the image as it is shown, where the surface lets
			// it be read
			swapchainReadable =
			  (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
			if (swapchainReadable)
				createInfo.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

			uint32_t queueFamilyIndices[] = {graphicsQueueFamily, presentQueueFamily};
			if (graphicsQueueFamily != presentQueueFamily) {
				createInfo.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
				createInfo.queueFamilyIndexCount = 2;
				createInfo.pQueueFamilyIndices = queueFamilyIndices;
			} else {
				createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
			}

			createInfo.preTransform = capabilities.currentTransform;
			// Opaque where the surface allows it, and otherwise whatever it does
			createInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
			if ((capabilities.supportedCompositeAlpha & createInfo.compositeAlpha) == 0) {
				for (VkCompositeAlphaFlagBitsKHR alpha :
				     {VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
				      VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR}) {
					if (capabilities.supportedCompositeAlpha & alpha) {
						createInfo.compositeAlpha = alpha;
						break;
					}
				}
			}
			createInfo.presentMode = presentMode;
			createInfo.clipped = VK_TRUE;
			// Handing the old swapchain over lets the presentation engine retire
			// its images in order rather than tear them away
			createInfo.oldSwapchain = oldSwapchain;

			VkResult result = vkCreateSwapchainKHR(device, &createInfo, nullptr, &swapchain);
			if (result != VK_SUCCESS) {
				SPRaise("Failed to create swapchain (error code: %d)", result);
			}

			// Retrieve swapchain images
			vkGetSwapchainImagesKHR(device, swapchain, &imageCount, nullptr);
			swapchainImages.resize(imageCount);
			vkGetSwapchainImagesKHR(device, swapchain, &imageCount, swapchainImages.data());

			swapchainImageFormat = surfaceFormat.format;

			SPLog("Vulkan swapchain created (%ux%u, %u images, present mode %d)",
				swapchainExtent.width, swapchainExtent.height, imageCount,
				static_cast<int>(presentMode));
		}

		void SDLVulkanDevice::CreateImageViews() {
			swapchainImageViews.resize(swapchainImages.size());

			for (size_t i = 0; i < swapchainImages.size(); i++) {
				VkImageViewCreateInfo createInfo{};
				createInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
				createInfo.image = swapchainImages[i];
				createInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
				createInfo.format = swapchainImageFormat;
				createInfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
				createInfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
				createInfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
				createInfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
				createInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
				createInfo.subresourceRange.baseMipLevel = 0;
				createInfo.subresourceRange.levelCount = 1;
				createInfo.subresourceRange.baseArrayLayer = 0;
				createInfo.subresourceRange.layerCount = 1;

				VkResult result = vkCreateImageView(device, &createInfo, nullptr, &swapchainImageViews[i]);
				if (result != VK_SUCCESS) {
					SPRaise("Failed to create image view (error code: %d)", result);
				}
			}

			SPLog("Created %zu swapchain image views", swapchainImageViews.size());

			// One renderFinished semaphore per swapchain image (see CreateSyncObjects).
			// Tied to the swapchain lifecycle so a resize that changes the image count
			// rebuilds them correctly.
			renderFinishedSemaphores.resize(swapchainImages.size());
			VkSemaphoreCreateInfo semaphoreInfo{};
			semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
			for (size_t i = 0; i < renderFinishedSemaphores.size(); i++) {
				if (vkCreateSemaphore(device, &semaphoreInfo, nullptr, &renderFinishedSemaphores[i]) != VK_SUCCESS) {
					SPRaise("Failed to create renderFinished semaphore");
				}
			}
		}

		void SDLVulkanDevice::CreateCommandPool() {
			VkCommandPoolCreateInfo poolInfo{};
			poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
			poolInfo.queueFamilyIndex = graphicsQueueFamily;
			poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;

			VkResult result = vkCreateCommandPool(device, &poolInfo, nullptr, &commandPool);
			if (result != VK_SUCCESS) {
				SPRaise("Failed to create command pool (error code: %d)", result);
			}

			SPLog("Vulkan command pool created");
		}

		void SDLVulkanDevice::CreateSyncObjects() {
			// imageAvailable semaphores and inFlightFences are per frame-in-flight.
			// renderFinished semaphores are per swapchain image instead (created in
			// CreateImageViews, destroyed in CleanupSwapchain): a binary semaphore
			// waited on by vkQueuePresentKHR must not be re-signalled until that
			// present's wait has drained, which is only guaranteed once the image is
			// re-acquired — so the semaphore must follow the image, not the frame.
			imageAvailableSemaphores.resize(MAX_FRAMES_IN_FLIGHT);
			inFlightFences.resize(MAX_FRAMES_IN_FLIGHT);
			imagesInFlight.resize(swapchainImages.size(), VK_NULL_HANDLE);

			VkSemaphoreCreateInfo semaphoreInfo{};
			semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

			VkFenceCreateInfo fenceInfo{};
			fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
			fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

			for (size_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
				if (vkCreateSemaphore(device, &semaphoreInfo, nullptr, &imageAvailableSemaphores[i]) != VK_SUCCESS ||
					vkCreateFence(device, &fenceInfo, nullptr, &inFlightFences[i]) != VK_SUCCESS) {
					SPRaise("Failed to create synchronization objects");
				}
			}

			SPLog("Vulkan synchronization objects created");
		}

		void SDLVulkanDevice::CleanupSwapchain() {
			// renderFinished semaphores are per swapchain image (see CreateSyncObjects).
			for (auto sem : renderFinishedSemaphores) {
				if (sem != VK_NULL_HANDLE)
					vkDestroySemaphore(device, sem, nullptr);
			}
			renderFinishedSemaphores.clear();

			for (auto imageView : swapchainImageViews) {
				vkDestroyImageView(device, imageView, nullptr);
			}
			swapchainImageViews.clear();

			if (swapchain != VK_NULL_HANDLE) {
				vkDestroySwapchainKHR(device, swapchain, nullptr);
				swapchain = VK_NULL_HANDLE;
			}
		}

		uint32_t SDLVulkanDevice::AcquireNextImage(VkSemaphore* outImageAvailableSemaphore, VkSemaphore* outRenderFinishedSemaphore) {
			// Note: Frame synchronization is handled by VulkanRenderer's fences in EndScene.
			// Removed redundant fence wait that was causing frame timing issues.

			uint32_t imageIndex;
			VkResult result = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
				imageAvailableSemaphores[currentFrame], VK_NULL_HANDLE, &imageIndex);

			// Out of date: no image was acquired, nor the semaphore signalled, so
			// the frame is dropped. Suboptimal: the image is acquired and has to
			// be presented. Either way the swapchain is rebuilt at the next frame
			// boundary, never under a frame already being recorded against it.
			if (result == VK_ERROR_OUT_OF_DATE_KHR) {
				swapchainStale = true;
				return UINT32_MAX;
			} else if (result == VK_SUBOPTIMAL_KHR) {
				swapchainStale = true;
			} else if (result != VK_SUCCESS) {
				SPRaise("Failed to acquire swapchain image (error code: %d)", result);
			}

			// imageAvailable follows the frame-in-flight; renderFinished follows the
			// acquired swapchain image (waited on by the matching vkQueuePresentKHR).
			*outImageAvailableSemaphore = imageAvailableSemaphores[currentFrame];
			*outRenderFinishedSemaphore = renderFinishedSemaphores[imageIndex];
			return imageIndex;
		}

		void SDLVulkanDevice::PresentImage(uint32_t imageIndex, VkSemaphore* waitSemaphores,
										   uint32_t waitSemaphoreCount) {
			VkPresentInfoKHR presentInfo{};
			presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
			presentInfo.waitSemaphoreCount = waitSemaphoreCount;
			presentInfo.pWaitSemaphores = waitSemaphores;

			VkSwapchainKHR swapchains[] = {swapchain};
			presentInfo.swapchainCount = 1;
			presentInfo.pSwapchains = swapchains;
			presentInfo.pImageIndices = &imageIndex;

			VkResult result = vkQueuePresentKHR(presentQueue, &presentInfo);

			if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
				swapchainStale = true;
			} else if (result != VK_SUCCESS) {
				SPRaise("Failed to present swapchain image (error code: %d)", result);
			}

			currentFrame = (currentFrame + 1) % MAX_FRAMES_IN_FLIGHT;
		}

		void SDLVulkanDevice::WaitForFences() {
			vkWaitForFences(device, 1, &inFlightFences[currentFrame], VK_TRUE, UINT64_MAX);
			vkResetFences(device, 1, &inFlightFences[currentFrame]);
		}

		bool SDLVulkanDevice::PrepareSwapchain() {
			if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED)
				return false;

			int width = 0, height = 0;
			SDL_Vulkan_GetDrawableSize(window, &width, &height);
			if (width <= 0 || height <= 0)
				return false;

			// `r_vsync` is followed between frames, as the window's size is
			if (GetVsyncSetting() != presentVsync)
				swapchainStale = true;

			if (!swapchainStale && static_cast<uint32_t>(width) == swapchainExtent.width &&
			    static_cast<uint32_t>(height) == swapchainExtent.height)
				return true;

			VkSurfaceCapabilitiesKHR capabilities;
			if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface,
			                                              &capabilities) != VK_SUCCESS)
				return false;
			const VkExtent2D extent = ChooseSwapchainExtent(capabilities);
			if (extent.width == 0 || extent.height == 0)
				return false;

			// The drawable size only says when to look: the swapchain follows the
			// extent the surface states, which can differ from it for good. A new
			// swapchain would then be no closer, only made again every frame.
			if (!swapchainStale && extent.width == swapchainExtent.width &&
			    extent.height == swapchainExtent.height)
				return true;

			RecreateSwapchain();
			return true;
		}

		void SDLVulkanDevice::RecreateSwapchain() {
			// Nothing may still use the old swapchain's images, views or
			// semaphores, nor the renderer's framebuffers over them
			vkDeviceWaitIdle(device);

			SDL_GetWindowSize(window, &w, &h);

			// The views and semaphores go first; the swapchain itself is handed
			// over to its successor and retired after it is made.
			VkSwapchainKHR oldSwapchain = swapchain;
			swapchain = VK_NULL_HANDLE;
			CleanupSwapchain();
			CreateSwapchain(oldSwapchain);
			vkDestroySwapchainKHR(device, oldSwapchain, nullptr);
			CreateImageViews();

			swapchainStale = false;
			swapchainGeneration++;
			SPLog("Swapchain recreated (%ux%u)", swapchainExtent.width, swapchainExtent.height);
		}

	} // namespace gui
} // namespace spades

#endif // USE_VULKAN
