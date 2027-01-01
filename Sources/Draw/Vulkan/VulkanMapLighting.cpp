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


#include "VulkanMapLighting.h"
#include "VulkanImage.h"
#include "VulkanImageWrapper.h"
#include "VulkanRenderer.h"
#include <Core/Debug.h>
#include <Core/Exception.h>
#include <Gui/SDLVulkanDevice.h>

namespace spades {
	namespace draw {

		namespace {
			constexpr std::uint32_t kBindingCount = 7;
		}

		VulkanMapLighting::VulkanMapLighting(VulkanRenderer& renderer)
		    : device(renderer.GetDevice()) {
			SPADES_MARK_FUNCTION();

			VkDevice vkDevice = device->GetDevice();

			try {
				VkDescriptorSetLayoutBinding bindings[kBindingCount]{};
				for (std::uint32_t i = 0; i < kBindingCount; ++i) {
					bindings[i].binding = i;
					bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
					bindings[i].descriptorCount = 1;
					bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
				}
				VkDescriptorSetLayoutCreateInfo layoutInfo{};
				layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
				layoutInfo.bindingCount = kBindingCount;
				layoutInfo.pBindings = bindings;
				if (vkCreateDescriptorSetLayout(vkDevice, &layoutInfo, nullptr, &setLayout) !=
				    VK_SUCCESS)
					SPRaise("Failed to create the map lighting set layout");

				VkDescriptorPoolSize poolSize{};
				poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				poolSize.descriptorCount = kBindingCount;
				VkDescriptorPoolCreateInfo poolInfo{};
				poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
				poolInfo.poolSizeCount = 1;
				poolInfo.pPoolSizes = &poolSize;
				poolInfo.maxSets = 1;
				if (vkCreateDescriptorPool(vkDevice, &poolInfo, nullptr, &descriptorPool) !=
				    VK_SUCCESS)
					SPRaise("Failed to create the map lighting descriptor pool");

				VkDescriptorSetAllocateInfo allocInfo{};
				allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
				allocInfo.descriptorPool = descriptorPool;
				allocInfo.descriptorSetCount = 1;
				allocInfo.pSetLayouts = &setLayout;
				if (vkAllocateDescriptorSets(vkDevice, &allocInfo, &descriptorSet) != VK_SUCCESS)
					SPRaise("Failed to allocate the map lighting descriptor set");

				// The shadow's `w` is the height the map reaches at a texel: at
				// its greatest, nothing is under it.
				noMapShadow = Handle<VulkanImage>(renderer.GetWhiteImage());
				if (!noMapShadow)
					SPRaise("The map lighting needs the white image");

				// The same atlas GL reads in BasicBlock.fs: 16x16 tiles of
				// occlusion, picked by the vertex
				{
					Handle<client::IImage> image =
					  renderer.RegisterImage("Textures/AmbientOcclusion.png");
					auto* wrapper = dynamic_cast<VulkanImageWrapper*>(image.GetPointerOrNull());
					if (wrapper && wrapper->GetVulkanImage()) {
						ambientOcclusionAtlas = Handle<VulkanImage>(wrapper->GetVulkanImage());
					} else {
						SPLog("Warning: failed to load Textures/AmbientOcclusion.png; the map "
						      "is drawn without its ambient occlusion");
						ambientOcclusionAtlas = noMapShadow;
					}
				}

				// Formats every device filters (the map's own volumes may be in
				// others: the shaders only see floats)
				openSky = CreateVolume(VK_FORMAT_R16G16_SFLOAT);
				noRadiosity = CreateVolume(VK_FORMAT_A2B10G10R10_UNORM_PACK32);
				ClearVolumes();

				VkSamplerCreateInfo samplerInfo{};
				samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
				samplerInfo.magFilter = VK_FILTER_NEAREST;
				samplerInfo.minFilter = VK_FILTER_NEAREST;
				samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
				samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				if (vkCreateSampler(vkDevice, &samplerInfo, nullptr, &volumeSampler) != VK_SUCCESS)
					SPRaise("Failed to create the map lighting placeholder sampler");

				ClearMap();
			} catch (...) {
				Destroy();
				throw;
			}
		}

		VulkanMapLighting::~VulkanMapLighting() {
			SPADES_MARK_FUNCTION();
			Destroy();
		}

		void VulkanMapLighting::Destroy() {
			VkDevice vkDevice = device->GetDevice();
			if (vkDevice == VK_NULL_HANDLE)
				return;

			if (volumeSampler != VK_NULL_HANDLE)
				vkDestroySampler(vkDevice, volumeSampler, nullptr);
			volumeSampler = VK_NULL_HANDLE;
			for (Volume* volume : {&openSky, &noRadiosity}) {
				if (volume->view != VK_NULL_HANDLE)
					vkDestroyImageView(vkDevice, volume->view, nullptr);
				if (volume->image != VK_NULL_HANDLE)
					vmaDestroyImage(device->GetAllocator(), volume->image, volume->allocation);
				*volume = Volume{};
			}
			// Frees the set with it
			if (descriptorPool != VK_NULL_HANDLE)
				vkDestroyDescriptorPool(vkDevice, descriptorPool, nullptr);
			descriptorPool = VK_NULL_HANDLE;
			descriptorSet = VK_NULL_HANDLE;
			if (setLayout != VK_NULL_HANDLE)
				vkDestroyDescriptorSetLayout(vkDevice, setLayout, nullptr);
			setLayout = VK_NULL_HANDLE;
		}

		VulkanMapLighting::Volume VulkanMapLighting::CreateVolume(VkFormat format) {
			Volume volume;

			VkImageCreateInfo imageInfo{};
			imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
			imageInfo.imageType = VK_IMAGE_TYPE_3D;
			imageInfo.format = format;
			imageInfo.extent = VkExtent3D{1, 1, 1};
			imageInfo.mipLevels = 1;
			imageInfo.arrayLayers = 1;
			imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
			imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
			imageInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
			imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
			imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

			VmaAllocationCreateInfo allocationInfo{};
			allocationInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;
			if (vmaCreateImage(device->GetAllocator(), &imageInfo, &allocationInfo, &volume.image,
			                   &volume.allocation, nullptr) != VK_SUCCESS)
				SPRaise("Failed to create a map lighting placeholder volume");

			VkImageViewCreateInfo viewInfo{};
			viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
			viewInfo.image = volume.image;
			viewInfo.viewType = VK_IMAGE_VIEW_TYPE_3D;
			viewInfo.format = format;
			viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
			if (vkCreateImageView(device->GetDevice(), &viewInfo, nullptr, &volume.view) !=
			    VK_SUCCESS) {
				vmaDestroyImage(device->GetAllocator(), volume.image, volume.allocation);
				SPRaise("Failed to create a map lighting placeholder view");
			}
			return volume;
		}

		void VulkanMapLighting::ClearVolumes() {
			VkDevice vkDevice = device->GetDevice();

			VkCommandBufferAllocateInfo allocInfo{};
			allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
			allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
			allocInfo.commandPool = device->GetCommandPool();
			allocInfo.commandBufferCount = 1;
			VkCommandBuffer commandBuffer;
			if (vkAllocateCommandBuffers(vkDevice, &allocInfo, &commandBuffer) != VK_SUCCESS)
				SPRaise("Failed to allocate the map lighting setup command buffer");

			auto submit = [&]() {
				if (vkEndCommandBuffer(commandBuffer) != VK_SUCCESS)
					SPRaise("Failed to record the map lighting setup");
				VkSubmitInfo submitInfo{};
				submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
				submitInfo.commandBufferCount = 1;
				submitInfo.pCommandBuffers = &commandBuffer;
				if (vkQueueSubmit(device->GetGraphicsQueue(), 1, &submitInfo, VK_NULL_HANDLE) !=
				    VK_SUCCESS)
					SPRaise("Failed to submit the map lighting setup");
				vkQueueWaitIdle(device->GetGraphicsQueue());
			};

			try {
				VkCommandBufferBeginInfo beginInfo{};
				beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
				beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
				if (vkBeginCommandBuffer(commandBuffer, &beginInfo) != VK_SUCCESS)
					SPRaise("Failed to begin the map lighting setup command buffer");

				const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
				const VkImage images[2] = {openSky.image, noRadiosity.image};

				VkImageMemoryBarrier barriers[2]{};
				for (int i = 0; i < 2; i++) {
					barriers[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
					barriers[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
					barriers[i].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
					barriers[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					barriers[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					barriers[i].image = images[i];
					barriers[i].subresourceRange = range;
					barriers[i].srcAccessMask = 0;
					barriers[i].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
				}
				vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
				                     VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2,
				                     barriers);

				// As the ambient shadow renderer clears its volume: the occlusion
				// gathered and its weight, both whole
				VkClearColorValue sky{};
				sky.float32[0] = 1.0F;
				sky.float32[1] = 1.0F;
				vkCmdClearColorImage(commandBuffer, openSky.image,
				                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &sky, 1, &range);

				// As the radiosity renderer clears its volumes: 0x200 of 0x3ff
				// in each channel decodes to no light
				VkClearColorValue dark{};
				dark.float32[0] = dark.float32[1] = dark.float32[2] = 512.0F / 1023.0F;
				vkCmdClearColorImage(commandBuffer, noRadiosity.image,
				                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dark, 1, &range);

				for (int i = 0; i < 2; i++) {
					barriers[i].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
					barriers[i].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
					barriers[i].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
					barriers[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
				}
				vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
				                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
				                     nullptr, 2, barriers);

				submit();
			} catch (...) {
				vkFreeCommandBuffers(vkDevice, device->GetCommandPool(), 1, &commandBuffer);
				throw;
			}
			vkFreeCommandBuffers(vkDevice, device->GetCommandPool(), 1, &commandBuffer);
		}

		void VulkanMapLighting::SetMap(const MapTextures& textures) {
			SPADES_MARK_FUNCTION();
			SPAssert(textures.mapShadow);
			Write(textures);
		}

		void VulkanMapLighting::ClearMap() {
			SPADES_MARK_FUNCTION();

			MapTextures neutral{};
			neutral.mapShadow = noMapShadow.GetPointerOrNull();
			neutral.ambientShadow = openSky.view;
			neutral.ambientShadowSampler = volumeSampler;
			neutral.radiosity.fill(noRadiosity.view);
			neutral.radiositySampler = volumeSampler;
			Write(neutral);
		}

		void VulkanMapLighting::Write(const MapTextures& textures) {
			VkDescriptorImageInfo infos[kBindingCount]{};
			for (VkDescriptorImageInfo& info : infos)
				info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

			infos[0].imageView = textures.mapShadow->GetImageView();
			infos[0].sampler = textures.mapShadow->GetSampler();
			infos[1].imageView = textures.ambientShadow;
			infos[1].sampler = textures.ambientShadowSampler;
			for (std::size_t i = 0; i < textures.radiosity.size(); i++) {
				infos[2 + i].imageView = textures.radiosity[i];
				infos[2 + i].sampler = textures.radiositySampler;
			}
			infos[6].imageView = ambientOcclusionAtlas->GetImageView();
			infos[6].sampler = ambientOcclusionAtlas->GetSampler();

			VkWriteDescriptorSet writes[kBindingCount]{};
			for (std::uint32_t i = 0; i < kBindingCount; i++) {
				writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				writes[i].dstSet = descriptorSet;
				writes[i].dstBinding = i;
				writes[i].descriptorCount = 1;
				writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				writes[i].pImageInfo = &infos[i];
			}
			vkUpdateDescriptorSets(device->GetDevice(), kBindingCount, writes, 0, nullptr);
		}

	} // namespace draw
} // namespace spades
