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

#include "VulkanGraphicsPipeline.h"

#include <Core/Debug.h>
#include <Core/Exception.h>

namespace spades {
	namespace draw {

		VulkanGraphicsPipeline::VulkanGraphicsPipeline() {
			inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
			inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

			rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
			rasterization.polygonMode = VK_POLYGON_MODE_FILL;
			rasterization.cullMode = VK_CULL_MODE_NONE;
			rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
			rasterization.lineWidth = 1.0f;

			multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
			multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

			depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

			dynamicStates = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
		}

		void VulkanGraphicsPipeline::AddStage(VkShaderStageFlagBits stage,
		                                      VkShaderModule shaderModule,
		                                      const VkSpecializationInfo* specialization) {
			VkPipelineShaderStageCreateInfo info{};
			info.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
			info.stage = stage;
			info.module = shaderModule;
			info.pName = "main";
			info.pSpecializationInfo = specialization;
			stages.push_back(info);
		}

		VkPipelineColorBlendAttachmentState VulkanGraphicsPipeline::OpaqueAttachment() {
			VkPipelineColorBlendAttachmentState state{};
			state.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
			                       VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
			return state;
		}

		VkPipelineColorBlendAttachmentState
		VulkanGraphicsPipeline::BlendedAttachment(VkBlendFactor srcColor, VkBlendFactor dstColor,
		                                          VkBlendFactor srcAlpha, VkBlendFactor dstAlpha) {
			VkPipelineColorBlendAttachmentState state = OpaqueAttachment();
			state.blendEnable = VK_TRUE;
			state.srcColorBlendFactor = srcColor;
			state.dstColorBlendFactor = dstColor;
			state.colorBlendOp = VK_BLEND_OP_ADD;
			state.srcAlphaBlendFactor = srcAlpha;
			state.dstAlphaBlendFactor = dstAlpha;
			state.alphaBlendOp = VK_BLEND_OP_ADD;
			return state;
		}

		VkPipeline VulkanGraphicsPipeline::Create(VkDevice device, VkPipelineCache cache,
		                                          const char* name) const {
			SPADES_MARK_FUNCTION();

			VkPipelineVertexInputStateCreateInfo vertexInput{};
			vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
			vertexInput.vertexBindingDescriptionCount = static_cast<uint32_t>(vertexBindings.size());
			vertexInput.pVertexBindingDescriptions = vertexBindings.data();
			vertexInput.vertexAttributeDescriptionCount =
			  static_cast<uint32_t>(vertexAttributes.size());
			vertexInput.pVertexAttributeDescriptions = vertexAttributes.data();

			// Both dynamic: their counts alone are part of the pipeline
			VkPipelineViewportStateCreateInfo viewport{};
			viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
			viewport.viewportCount = 1;
			viewport.scissorCount = 1;

			VkPipelineColorBlendStateCreateInfo colorBlend{};
			colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
			colorBlend.attachmentCount = static_cast<uint32_t>(colorAttachments.size());
			colorBlend.pAttachments = colorAttachments.data();

			VkPipelineDynamicStateCreateInfo dynamic{};
			dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
			dynamic.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
			dynamic.pDynamicStates = dynamicStates.data();

			VkGraphicsPipelineCreateInfo info{};
			info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
			info.flags = flags;
			info.stageCount = static_cast<uint32_t>(stages.size());
			info.pStages = stages.data();
			info.pVertexInputState = &vertexInput;
			info.pInputAssemblyState = &inputAssembly;
			info.pViewportState = &viewport;
			info.pRasterizationState = &rasterization;
			info.pMultisampleState = &multisample;
			info.pDepthStencilState = &depthStencil;
			info.pColorBlendState = &colorBlend;
			info.pDynamicState = &dynamic;
			info.layout = layout;
			info.renderPass = renderPass;
			info.subpass = subpass;
			info.basePipelineHandle = basePipeline;
			info.basePipelineIndex = -1;

			VkPipeline pipeline = VK_NULL_HANDLE;
			const VkResult result =
			  vkCreateGraphicsPipelines(device, cache, 1, &info, nullptr, &pipeline);
			if (result != VK_SUCCESS)
				SPRaise("Failed to create the %s pipeline (error %d)", name, (int)result);
			return pipeline;
		}

	} // namespace draw
} // namespace spades
