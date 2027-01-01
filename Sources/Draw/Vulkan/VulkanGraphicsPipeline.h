/*
 Copyright (c) 2026 Fran6nd, ZeroSpades developers.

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

#include <vector>

#include <vulkan/vulkan.h>

namespace spades {
	namespace draw {

		/**
		 * What a graphics pipeline is created from, every renderer's: the Vulkan
		 * state structures themselves, set to the state most pipelines share, which
		 * a renderer changes where its own differs before calling `Create`.
		 *
		 * As made: a triangle list without vertex input, filled, neither culled nor
		 * depth-biased, counter-clockwise front faces, one sample, no depth or
		 * stencil test, no colour attachment, and a dynamic viewport and scissor.
		 * `layout` and `renderPass` must be given, and a stage or more.
		 */
		struct VulkanGraphicsPipeline {
			std::vector<VkPipelineShaderStageCreateInfo> stages;
			std::vector<VkVertexInputBindingDescription> vertexBindings;
			std::vector<VkVertexInputAttributeDescription> vertexAttributes;
			VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
			VkPipelineRasterizationStateCreateInfo rasterization{};
			VkPipelineMultisampleStateCreateInfo multisample{};
			VkPipelineDepthStencilStateCreateInfo depthStencil{};
			/** One for each colour attachment of the subpass */
			std::vector<VkPipelineColorBlendAttachmentState> colorAttachments;
			std::vector<VkDynamicState> dynamicStates;

			VkPipelineLayout layout = VK_NULL_HANDLE;
			VkRenderPass renderPass = VK_NULL_HANDLE;
			uint32_t subpass = 0;

			/** `VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT`, or
			 * `VK_PIPELINE_CREATE_DERIVATIVE_BIT` with `basePipeline` */
			VkPipelineCreateFlags flags = 0;
			VkPipeline basePipeline = VK_NULL_HANDLE;

			VulkanGraphicsPipeline();

			/** Adds a stage running `main` of `shaderModule`, which must last until
			 * `Create` returns, as `specialization` must */
			void AddStage(VkShaderStageFlagBits stage, VkShaderModule shaderModule,
			              const VkSpecializationInfo* specialization = nullptr);

			/** Replaces the stages, keeping everything else: for the next of
			 * several pipelines that differ by their shaders */
			void ClearStages() { stages.clear(); }

			/** A colour attachment written as it is drawn, without blending */
			static VkPipelineColorBlendAttachmentState OpaqueAttachment();
			/** A colour attachment blended by `srcColor`/`dstColor` and
			 * `srcAlpha`/`dstAlpha`, added */
			static VkPipelineColorBlendAttachmentState
			BlendedAttachment(VkBlendFactor srcColor, VkBlendFactor dstColor, VkBlendFactor srcAlpha,
			                  VkBlendFactor dstAlpha);

			/** Creates the pipeline; raises, naming `name`, if it cannot be */
			VkPipeline Create(VkDevice device, VkPipelineCache cache, const char* name) const;
		};

	} // namespace draw
} // namespace spades
