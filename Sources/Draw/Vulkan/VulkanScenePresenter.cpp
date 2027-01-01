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

#include "VulkanScenePresenter.h"

#include <Core/Debug.h>
#include <Core/Exception.h>
#include <Gui/SDLVulkanDevice.h>

#include "VulkanGraphicsPipeline.h"
#include "VulkanImage.h"
#include "VulkanPushConstants.h"
#include "VulkanRenderer.h"
#include "VulkanShaderModule.h"

namespace spades {
	namespace draw {
		namespace {
			/** ScenePresent.frag's push constants */
			struct PresentPushConstants {
				// 1 when the swapchain does not encode sRGB itself
				float encode;
			};
		} // namespace

		VulkanScenePresenter::VulkanScenePresenter(VulkanRenderer& renderer,
		                                           VkRenderPass swapchainRenderPass)
		    : renderer(renderer), device(renderer.GetDevice()->GetDevice()) {
			SPADES_MARK_FUNCTION();

			VkDescriptorSetLayoutBinding binding{};
			binding.binding = 0;
			binding.descriptorCount = 1;
			binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
			VkDescriptorSetLayoutCreateInfo setLayoutInfo{};
			setLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
			setLayoutInfo.bindingCount = 1;
			setLayoutInfo.pBindings = &binding;
			if (vkCreateDescriptorSetLayout(device, &setLayoutInfo, nullptr, &setLayout) !=
			    VK_SUCCESS)
				SPRaise("Failed to create the scene presenter's descriptor set layout");

			const VkPushConstantRange pushRange =
			  PushConstantRange<PresentPushConstants>(VK_SHADER_STAGE_FRAGMENT_BIT);
			VkPipelineLayoutCreateInfo layoutInfo{};
			layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
			layoutInfo.setLayoutCount = 1;
			layoutInfo.pSetLayouts = &setLayout;
			layoutInfo.pushConstantRangeCount = 1;
			layoutInfo.pPushConstantRanges = &pushRange;
			if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
				SPRaise("Failed to create the scene presenter's pipeline layout");

			nearestSampler = CreateSampler(VK_FILTER_NEAREST);
			linearSampler = CreateSampler(VK_FILTER_LINEAR);

			sets.reset(new VulkanDescriptorSetCache(
			  renderer.GetDevice(), setLayout, {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}}));

			CreatePipeline(swapchainRenderPass);
		}

		VulkanScenePresenter::~VulkanScenePresenter() {
			SPADES_MARK_FUNCTION();

			sets.reset();
			if (pipeline != VK_NULL_HANDLE)
				vkDestroyPipeline(device, pipeline, nullptr);
			if (linearSampler != VK_NULL_HANDLE)
				vkDestroySampler(device, linearSampler, nullptr);
			if (nearestSampler != VK_NULL_HANDLE)
				vkDestroySampler(device, nearestSampler, nullptr);
			if (pipelineLayout != VK_NULL_HANDLE)
				vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
			if (setLayout != VK_NULL_HANDLE)
				vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
		}

		VkSampler VulkanScenePresenter::CreateSampler(VkFilter filter) {
			VkSamplerCreateInfo info{};
			info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
			info.magFilter = filter;
			info.minFilter = filter;
			info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
			info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
			info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
			info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
			info.maxAnisotropy = 1.0F;
			VkSampler sampler = VK_NULL_HANDLE;
			if (vkCreateSampler(device, &info, nullptr, &sampler) != VK_SUCCESS)
				SPRaise("Failed to create a scene presenter sampler");
			return sampler;
		}

		void VulkanScenePresenter::CreatePipeline(VkRenderPass swapchainRenderPass) {
			VulkanShaderModule vertexModule(device,
			                                "Shaders/Vulkan/PostFilters/PassThrough.vk.vs.spv");
			VulkanShaderModule fragmentModule(device, "Shaders/Vulkan/ScenePresent.frag.spv");

			// A full-screen triangle that replaces what is underneath
			VulkanGraphicsPipeline desc;
			desc.AddStage(VK_SHADER_STAGE_VERTEX_BIT, vertexModule);
			desc.AddStage(VK_SHADER_STAGE_FRAGMENT_BIT, fragmentModule);
			desc.colorAttachments = {VulkanGraphicsPipeline::OpaqueAttachment()};
			desc.layout = pipelineLayout;
			desc.renderPass = swapchainRenderPass;
			pipeline = desc.Create(device, renderer.GetPipelineCache(), "scene present");
		}

		void VulkanScenePresenter::SwapchainRenderPassChanged(VkRenderPass swapchainRenderPass) {
			SPADES_MARK_FUNCTION();

			vkDestroyPipeline(device, pipeline, nullptr);
			pipeline = VK_NULL_HANDLE;
			CreatePipeline(swapchainRenderPass);
		}

		void VulkanScenePresenter::Prepare(VkCommandBuffer commandBuffer, VulkanImage& scene) {
			// The scene's submission, ahead of this one on the queue, last wrote
			// the image by rendering into it, copying to it or computing it, and
			// left it to be read by shaders
			VkImageMemoryBarrier barrier{};
			barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image = scene.GetImage();
			barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
			barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
			                        VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			vkCmdPipelineBarrier(commandBuffer,
			                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
			                       VK_PIPELINE_STAGE_TRANSFER_BIT |
			                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
			                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
			                     &barrier);
		}

		void VulkanScenePresenter::Draw(VkCommandBuffer commandBuffer, VulkanImage& scene,
		                                VkFilter filter) {
			SPADES_MARK_FUNCTION();

			const VkExtent2D extent = renderer.GetDevice()->GetSwapchainExtent();
			const VkViewport viewport{
			  0.0F, 0.0F, static_cast<float>(extent.width), static_cast<float>(extent.height),
			  0.0F, 1.0F};
			const VkRect2D scissor{{0, 0}, extent};
			vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
			vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

			const VkDescriptorSet set = sets->Get(
			  scene.GetImageView(), filter == VK_FILTER_NEAREST ? nearestSampler : linearSampler);
			vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
			vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout,
			                        0, 1, &set, 0, nullptr);
			PushConstants(
			  commandBuffer, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
			  PresentPushConstants{renderer.GetDevice()->SwapchainEncodesSrgb() ? 0.0F : 1.0F});
			vkCmdDraw(commandBuffer, 3, 1, 0, 0);
		}
	} // namespace draw
} // namespace spades
