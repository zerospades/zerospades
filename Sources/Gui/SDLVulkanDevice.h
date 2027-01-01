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

#pragma once

#include <ZeroSpades.h>

#if USE_VULKAN

#include <vector>
#include <vulkan/vulkan.h>
#include <Imports/SDL.h>
#include <Core/RefCountedObject.h>
#include <Draw/Vulkan/VulkanFramesInFlight.h>
#include <Draw/Vulkan/VulkanMemoryAllocator.h>

namespace spades {
	namespace gui {

		class SDLVulkanDevice : public RefCountedObject {
			SDL_Window* window;
			int w, h;

			// Vulkan core objects
			VkInstance instance;
			VkSurfaceKHR surface;
			VkPhysicalDevice physicalDevice;
			VkDevice device;

			// Queue families and queues
			uint32_t graphicsQueueFamily;
			uint32_t presentQueueFamily;
			VkQueue graphicsQueue;
			VkQueue presentQueue;

			// Swapchain
			VkSwapchainKHR swapchain;
			/** Undefined until the first swapchain is made; every later one keeps it. */
			VkFormat swapchainImageFormat = VK_FORMAT_UNDEFINED;
			VkColorSpaceKHR swapchainColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
			bool swapchainReadable = false;
			VkExtent2D swapchainExtent;
			/** How the swapchain presents, as chosen from `r_vsync`. */
			VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
			std::vector<VkImage> swapchainImages;
			std::vector<VkImageView> swapchainImageViews;

			// Command pools and buffers
			VkCommandPool commandPool;

			// Synchronization primitives
			std::vector<VkSemaphore> imageAvailableSemaphores;
			std::vector<VkSemaphore> renderFinishedSemaphores;
			std::vector<VkFence> inFlightFences;
			std::vector<VkFence> imagesInFlight;
			uint32_t currentFrame;

			// VMA allocator
			VmaAllocator allocator;
			bool dedicatedAllocEnabled;
			bool bindMemory2Enabled;

			// Optional Vulkan device features. Each is true only if the physical
			// device reports support AND we requested it in CreateLogicalDevice.
			bool samplerAnisotropySupported{false};
			/** The highest anisotropy a sampler may ask for: 1 without the feature */
			float maxSamplerAnisotropy{1.0F};
			bool sampleRateShadingSupported{false};
			bool fillModeNonSolidSupported{false};
			bool wideLinesSupported{false};
			bool geometryShaderSupported{false};

			// MSAA sample counts. `maxUsableSampleCount` is the highest count the
			// device supports for both colour and depth framebuffer attachments;
			// `sampleCount` is the count actually selected from `r_multisamples`,
			// clamped down to what the device allows. Both are resolved once, when
			// the physical device is picked, and stay fixed for the session
			// (`r_multisamples` is a Latch setting).
			VkSampleCountFlagBits maxUsableSampleCount{VK_SAMPLE_COUNT_1_BIT};
			VkSampleCountFlagBits sampleCount{VK_SAMPLE_COUNT_1_BIT};

			// Swapchain generation counter, incremented on every successful recreation
		uint32_t swapchainGeneration{0};
			/** Set when acquiring or presenting found the swapchain out of date or
			 * suboptimal; acted on by the next `PrepareSwapchain` */
			bool swapchainStale{false};
			/** `r_vsync` as the swapchain's present mode was chosen from: 1 with
			 * vsync, 0 without. A change rebuilds the swapchain at the next frame
			 * boundary. */
			int presentVsync{1};

			/** Whether the validation layers are on: asked for (debug builds, or
			 * `ZS_VULKAN_VALIDATION`) and found */
			bool validationEnabled{false};
			VkDebugUtilsMessengerEXT debugMessenger{VK_NULL_HANDLE};

			// Helper methods
			void CreateInstance();
			void SetupDebugMessenger();
			void CreateSurface();
			void PickPhysicalDevice();
			void ResolveSampleCount();
			void CreateLogicalDevice();
			void CreateAllocator();
			/** The extent a swapchain for `capabilities` gets: 0x0 while the
			 * surface has no area */
			VkExtent2D ChooseSwapchainExtent(const VkSurfaceCapabilitiesKHR& capabilities) const;
			/** Creates the swapchain, handing `oldSwapchain` over to it if any */
			void CreateSwapchain(VkSwapchainKHR oldSwapchain = VK_NULL_HANDLE);
			void RecreateSwapchain();
			void CreateImageViews();
			void CreateCommandPool();
			void CreateSyncObjects();

			// Cleanup methods
			void CleanupSwapchain();
			/** Destroys all there is, for the destructor and for a constructor
			 * that failed part way. */
			void Destroy();

		protected:
			~SDLVulkanDevice();

		public:
			SDLVulkanDevice(SDL_Window* window);

			/** The device extensions the renderer cannot do without: a device
			 * lacking any of them is never picked. */
			static const std::vector<const char*>& GetRequiredDeviceExtensions();

			/** Whether `physicalDevice` has every required device extension */
			static bool HasRequiredDeviceExtensions(VkPhysicalDevice physicalDevice);

			// Getters for Vulkan objects
			VkInstance GetInstance() const { return instance; }
			VkDevice GetDevice() const { return device; }
			VkPhysicalDevice GetPhysicalDevice() const { return physicalDevice; }
			VmaAllocator GetAllocator() const { return allocator; }
			VkQueue GetGraphicsQueue() const { return graphicsQueue; }
			VkQueue GetPresentQueue() const { return presentQueue; }
			VkSwapchainKHR GetSwapchain() const { return swapchain; }
			VkFormat GetSwapchainImageFormat() const { return swapchainImageFormat; }
			VkExtent2D GetSwapchainExtent() const { return swapchainExtent; }
			/** Whether the swapchain's images can be copied from (screenshots) */
			bool IsSwapchainReadable() const { return swapchainReadable; }
			VkPresentModeKHR GetPresentMode() const { return presentMode; }
			const std::vector<VkImageView>& GetSwapchainImageViews() const { return swapchainImageViews; }
			VkImage GetSwapchainImage(uint32_t index) const { return swapchainImages[index]; }
			VkCommandPool GetCommandPool() const { return commandPool; }
			uint32_t GetGraphicsQueueFamily() const { return graphicsQueueFamily; }

			// Frame management
			uint32_t AcquireNextImage(VkSemaphore* outImageAvailableSemaphore, VkSemaphore* outRenderFinishedSemaphore);
			void PresentImage(uint32_t imageIndex, VkSemaphore* waitSemaphores, uint32_t waitSemaphoreCount);
			void WaitForFences();

			// Frame index (cycles 0..draw::MaxFramesInFlight-1)
			uint32_t GetCurrentFrame() const { return currentFrame; }
			uint32_t GetMaxFramesInFlight() const { return draw::MaxFramesInFlight; }

			// Screen dimensions
			int ScreenWidth() const { return w; }
			int ScreenHeight() const { return h; }

			/**
			 * Brings the swapchain in line with the surface, at a frame boundary,
			 * before an image is acquired: rebuilds it when acquiring or presenting
			 * reported it out of date or suboptimal, the extent it would be made
			 * with changed, or `r_vsync` did. Nothing recorded against the old one can be
			 * in use then.
			 *
			 * Returns false while the surface has no area (a minimised window): no
			 * swapchain can be made for it, and the frame is to be skipped.
			 */
			bool PrepareSwapchain();

			// Returns a monotonically increasing counter, bumped on each swapchain recreation.
			// Callers can compare against a cached value to detect when dependent resources
			// (framebuffers, depth image) need to be rebuilt.
			uint32_t GetSwapchainGeneration() const { return swapchainGeneration; }

			// Optional Vulkan feature availability. Renderers must consult these
			// before relying on a feature so they can degrade gracefully on
			// implementations that lack it (notably MoltenVK on macOS).
			bool HasSamplerAnisotropy() const { return samplerAnisotropySupported; }
			/** The highest anisotropy a sampler may ask for, 1 where the device has
			 * no anisotropic filtering */
			float GetMaxSamplerAnisotropy() const { return maxSamplerAnisotropy; }
			bool HasSampleRateShading() const { return sampleRateShadingSupported; }
			bool HasFillModeNonSolid() const { return fillModeNonSolidSupported; }
			bool HasWideLines() const { return wideLinesSupported; }
			bool HasGeometryShader() const { return geometryShaderSupported; }

			// MSAA sample count selected for the offscreen scene attachments
			// (VK_SAMPLE_COUNT_1_BIT when MSAA is off). Scene render passes,
			// framebuffer images and pipeline multisample state must all agree on
			// this value. The highest count the hardware can actually use is
			// exposed separately for diagnostics.
			VkSampleCountFlagBits GetSampleCount() const { return sampleCount; }
			VkSampleCountFlagBits GetMaxUsableSampleCount() const { return maxUsableSampleCount; }
		};

	} // namespace gui
} // namespace spades

#endif // USE_VULKAN
