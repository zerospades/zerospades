/*
 Copyright (c) 2026 Fran6nd, ZeroSpades developers.

 This file is part of ZeroSpades, a fork of OpenSpades.

 ZeroSpades is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 ZeroSpades is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with ZeroSpades.  If not, see <http://www.gnu.org/licenses/>.

 */

#pragma once

#include <memory>
#include <vector>

#include <vulkan/vulkan.h>

#include <Client/IRenderer.h>
#include <Core/Math.h>
#include <Core/RefCountedObject.h>

namespace spades {
	namespace gui {
		class SDLVulkanDevice;
	}
	namespace draw {
		class VulkanRenderer;
		class VulkanImage;
		class VulkanOptimizedVoxelModel;

		/**
		 * Draws the models of `IRenderer::DrawModelOverlay`. The 2D layer has no
		 * depth to sort a model's faces with, so each model is drawn, as GL draws
		 * it over the 2D layer, into a target of its own, sized to where it lands
		 * on screen; the 2D layer then draws that target as an image, at the place
		 * in its queue the model was asked for. The targets are drawn before the
		 * 2D layer, in the frame's last command buffer.
		 */
		class VulkanModelOverlayRenderer {
		public:
			/** Where the 2D layer draws a model's target, in its units */
			struct Placement {
				Handle<VulkanImage> image;
				AABB2 rect;        // on screen
				Vector2 texelSize; // of the target, what of it the model was drawn in
			};

			explicit VulkanModelOverlayRenderer(VulkanRenderer&);
			~VulkanModelOverlayRenderer();

			VulkanModelOverlayRenderer(const VulkanModelOverlayRenderer&) = delete;
			VulkanModelOverlayRenderer& operator=(const VulkanModelOverlayRenderer&) = delete;

			/** Queues a model; no image when none of it is on screen */
			Placement Add(VulkanOptimizedVoxelModel&, const client::ModelOverlayParam&,
			              bool outline, bool physicalLighting);

			/** Draws the queued models into their targets, outside any render pass.
			 * The targets stay with the swapchain image until it is drawn again. */
			void Record(VkCommandBuffer, uint32_t imageIndex);

			/** Drops what a frame that is not drawn queued */
			void Discard();

		private:
			struct Target;
			struct Job;

			VulkanRenderer& renderer;
			Handle<gui::SDLVulkanDevice> device;
			/** The previews' depth format: 32-bit float where the device has it */
			VkFormat depthFormat;

			VkRenderPass renderPass = VK_NULL_HANDLE;
			VkDescriptorSetLayout descriptorSetLayout = VK_NULL_HANDLE;
			VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
			VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
			VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
			VkPipeline pipeline = VK_NULL_HANDLE;
			VkPipeline outlinePipeline = VK_NULL_HANDLE;
			Handle<VulkanImage> ambientOcclusionAtlas;

			std::vector<Job> jobs;
			/** The targets of the queued models */
			std::vector<std::unique_ptr<Target>> pendingTargets;
			/** Those a swapchain image's last frame drew, by image */
			std::vector<std::vector<std::unique_ptr<Target>>> inFlightTargets;
			/** Those nothing draws or reads any more */
			std::vector<std::unique_ptr<Target>> freeTargets;

			void CreatePipeline();
			bool PrepareAtlas();
			std::unique_ptr<Target> TakeTarget(uint32_t width, uint32_t height);
		};
	} // namespace draw
} // namespace spades
