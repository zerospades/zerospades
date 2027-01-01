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

#include <vulkan/vulkan.h>

#include "VulkanDescriptorSetCache.h"

namespace spades {
	namespace draw {
		class VulkanRenderer;
		class VulkanImage;

		/**
		 * Draws the finished scene onto the swapchain image, first in the pass the
		 * 2D layer is drawn in, at the swapchain's size and in the encoding its
		 * format asks for: a format that encodes sRGB is given the scene's linear
		 * light, any other is given it already encoded.
		 */
		class VulkanScenePresenter {
			VulkanRenderer& renderer;
			VkDevice device;

			VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
			VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
			VkPipeline pipeline = VK_NULL_HANDLE;
			VkSampler nearestSampler = VK_NULL_HANDLE;
			VkSampler linearSampler = VK_NULL_HANDLE;

			/** A set per scene image and sampler: made once the layout is */
			std::unique_ptr<VulkanDescriptorSetCache> sets;

			VkSampler CreateSampler(VkFilter);
			void CreatePipeline(VkRenderPass swapchainRenderPass);

		public:
			/** `swapchainRenderPass` is the one the 2D drawing records into. */
			VulkanScenePresenter(VulkanRenderer&, VkRenderPass swapchainRenderPass);
			~VulkanScenePresenter();

			VulkanScenePresenter(const VulkanScenePresenter&) = delete;
			VulkanScenePresenter& operator=(const VulkanScenePresenter&) = delete;

			/** The swapchain's format changed, and the pass drawn into with it. */
			void SwapchainRenderPassChanged(VkRenderPass swapchainRenderPass);

			/**
			 * Makes what an earlier submission wrote to `scene` visible to the
			 * draw. Recorded outside a render pass.
			 */
			void Prepare(VkCommandBuffer, VulkanImage& scene);

			/**
			 * Records the scene over the whole swapchain image, into the swapchain
			 * render pass under way, stretched with `filter` where the sizes differ.
			 */
			void Draw(VkCommandBuffer, VulkanImage& scene, VkFilter filter);
		};
	} // namespace draw
} // namespace spades
