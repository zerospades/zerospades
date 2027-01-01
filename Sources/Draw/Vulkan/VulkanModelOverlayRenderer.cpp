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

#include "VulkanModelOverlayRenderer.h"
#include "VulkanFormatSupport.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

#include "VulkanImage.h"
#include "VulkanImageWrapper.h"
#include "VulkanOptimizedVoxelModel.h"
#include "VulkanPushConstants.h"
#include "VulkanRenderer.h"
#include "VulkanSpirvCache.h"
#include <Core/Debug.h>
#include <Core/Exception.h>
#include <Gui/SDLVulkanDevice.h>

namespace spades {
	namespace draw {
		namespace {
			// As GL's: how far along the depth axis, either way, a model's overlay
			// space may put it (GLOptimizedVoxelModel's kOverlayDepthRange)
			constexpr float kOverlayDepthRange = 2048.0F;

			constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;

			// Targets come in steps of this many pixels, so that a model turning
			// from frame to frame finds one again instead of making one
			constexpr uint32_t kTargetStep = 64;
			// Kept for later frames past what the frames in flight hold
			constexpr size_t kMaxFreeTargets = 16;

			/** ModelOverlay.vert's OverlayConstants */
			struct OverlayConstants {
				float clipMatrix[16];
				float axisX[4];
				float axisY[4];
				float axisZ[4];
				float customColorMode[4];
			};
			static_assert(sizeof(OverlayConstants) <= kPortablePushConstantsSize,
			              "push constants must fit the 128 bytes every device has (VulkanPushConstants.h)");

			enum : int { ModeLit = 0, ModeLitPhysically = 1, ModeOutline = 2 };

			uint32_t RoundUp(uint32_t v) { return (v + kTargetStep - 1) / kTargetStep * kTargetStep; }
		} // namespace

		struct VulkanModelOverlayRenderer::Target {
			VkDevice vkDevice;
			Handle<VulkanImage> color;
			Handle<VulkanImage> depth;
			VkFramebuffer framebuffer = VK_NULL_HANDLE;
			uint32_t width, height;
			/** What was drawn into it, kept until the GPU is done with it */
			Handle<VulkanOptimizedVoxelModel> model;

			~Target() {
				if (framebuffer != VK_NULL_HANDLE)
					vkDestroyFramebuffer(vkDevice, framebuffer, nullptr);
			}
		};

		struct VulkanModelOverlayRenderer::Job {
			Target* target;
			uint32_t width, height; // what of the target the model takes
			OverlayConstants constants;
			bool outline;
			float outlineDepthBias; // in clip-space depth
		};

		VulkanModelOverlayRenderer::VulkanModelOverlayRenderer(VulkanRenderer& r)
		    : renderer(r), device(r.GetDevice()) {
			depthFormat = ChooseDepthFormat(device->GetPhysicalDevice(),
			                                VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
			CreatePipeline();
		}

		VulkanModelOverlayRenderer::~VulkanModelOverlayRenderer() {
			VkDevice vkDevice = device->GetDevice();
			jobs.clear();
			pendingTargets.clear();
			inFlightTargets.clear();
			freeTargets.clear();
			if (pipeline != VK_NULL_HANDLE)
				vkDestroyPipeline(vkDevice, pipeline, nullptr);
			if (outlinePipeline != VK_NULL_HANDLE)
				vkDestroyPipeline(vkDevice, outlinePipeline, nullptr);
			if (pipelineLayout != VK_NULL_HANDLE)
				vkDestroyPipelineLayout(vkDevice, pipelineLayout, nullptr);
			if (descriptorPool != VK_NULL_HANDLE)
				vkDestroyDescriptorPool(vkDevice, descriptorPool, nullptr);
			if (descriptorSetLayout != VK_NULL_HANDLE)
				vkDestroyDescriptorSetLayout(vkDevice, descriptorSetLayout, nullptr);
			if (renderPass != VK_NULL_HANDLE)
				vkDestroyRenderPass(vkDevice, renderPass, nullptr);
		}

		void VulkanModelOverlayRenderer::CreatePipeline() {
			SPADES_MARK_FUNCTION();
			VkDevice vkDevice = device->GetDevice();

			// Colour cleared to nothing, read by the 2D layer after; depth only
			// for the model's own faces
			std::array<VkAttachmentDescription, 2> attachments{};
			attachments[0].format = kColorFormat;
			attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
			attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
			attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
			attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
			attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			attachments[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			attachments[1] = attachments[0];
			attachments[1].format = depthFormat;
			attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
			attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

			VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
			VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

			VkSubpassDescription subpass{};
			subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
			subpass.colorAttachmentCount = 1;
			subpass.pColorAttachments = &colorRef;
			subpass.pDepthStencilAttachment = &depthRef;

			// A target the 2D layer read in an earlier frame is drawn again; what
			// is drawn is read by the 2D layer next
			std::array<VkSubpassDependency, 2> dependencies{};
			dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
			dependencies[0].dstSubpass = 0;
			dependencies[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
			                               VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
			dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
			                               VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
			dependencies[0].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
			dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
			                                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
			                                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
			dependencies[1].srcSubpass = 0;
			dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
			dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
			dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
			dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

			VkRenderPassCreateInfo renderPassInfo{};
			renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
			renderPassInfo.attachmentCount = (uint32_t)attachments.size();
			renderPassInfo.pAttachments = attachments.data();
			renderPassInfo.subpassCount = 1;
			renderPassInfo.pSubpasses = &subpass;
			renderPassInfo.dependencyCount = (uint32_t)dependencies.size();
			renderPassInfo.pDependencies = dependencies.data();
			if (vkCreateRenderPass(vkDevice, &renderPassInfo, nullptr, &renderPass) != VK_SUCCESS)
				SPRaise("Failed to create the model overlay render pass");

			// The ambient-occlusion atlas
			VkDescriptorSetLayoutBinding binding{};
			binding.binding = 0;
			binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			binding.descriptorCount = 1;
			binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
			VkDescriptorSetLayoutCreateInfo layoutInfo{};
			layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
			layoutInfo.bindingCount = 1;
			layoutInfo.pBindings = &binding;
			if (vkCreateDescriptorSetLayout(vkDevice, &layoutInfo, nullptr,
			                                &descriptorSetLayout) != VK_SUCCESS)
				SPRaise("Failed to create the model overlay descriptor set layout");

			VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
			VkDescriptorPoolCreateInfo poolInfo{};
			poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
			poolInfo.maxSets = 1;
			poolInfo.poolSizeCount = 1;
			poolInfo.pPoolSizes = &poolSize;
			if (vkCreateDescriptorPool(vkDevice, &poolInfo, nullptr, &descriptorPool) != VK_SUCCESS)
				SPRaise("Failed to create the model overlay descriptor pool");

			VkPushConstantRange pushRange{};
			pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
			pushRange.size = sizeof(OverlayConstants);
			VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
			pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
			pipelineLayoutInfo.setLayoutCount = 1;
			pipelineLayoutInfo.pSetLayouts = &descriptorSetLayout;
			pipelineLayoutInfo.pushConstantRangeCount = 1;
			pipelineLayoutInfo.pPushConstantRanges = &pushRange;
			if (vkCreatePipelineLayout(vkDevice, &pipelineLayoutInfo, nullptr, &pipelineLayout) !=
			    VK_SUCCESS)
				SPRaise("Failed to create the model overlay pipeline layout");

			auto makeModule = [&](const char* path) {
				std::vector<uint32_t> code = SpirvCache::Load(path);
				VkShaderModuleCreateInfo info{};
				info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
				info.codeSize = code.size() * sizeof(uint32_t);
				info.pCode = code.data();
				VkShaderModule module;
				if (vkCreateShaderModule(vkDevice, &info, nullptr, &module) != VK_SUCCESS)
					SPRaise("Failed to create shader module %s", path);
				return module;
			};
			VkShaderModule vertModule = makeModule("Shaders/Vulkan/ModelOverlay.vert.spv");
			VkShaderModule fragModule = makeModule("Shaders/Vulkan/ModelOverlay.frag.spv");

			std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
			stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
			stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
			stages[0].module = vertModule;
			stages[0].pName = "main";
			stages[1] = stages[0];
			stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
			stages[1].module = fragModule;

			VkVertexInputBindingDescription vertexBinding;
			std::array<VkVertexInputAttributeDescription, 5> vertexAttributes;
			VulkanOptimizedVoxelModel::GetVertexInput(vertexBinding, vertexAttributes);
			VkPipelineVertexInputStateCreateInfo vertexInput{};
			vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
			vertexInput.vertexBindingDescriptionCount = 1;
			vertexInput.pVertexBindingDescriptions = &vertexBinding;
			vertexInput.vertexAttributeDescriptionCount = (uint32_t)vertexAttributes.size();
			vertexInput.pVertexAttributeDescriptions = vertexAttributes.data();

			VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
			inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
			inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

			VkPipelineViewportStateCreateInfo viewportState{};
			viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
			viewportState.viewportCount = 1;
			viewportState.scissorCount = 1;

			// Nothing culled: the depth test sorts the faces, whichever way the
			// model's matrix turns their winding
			VkPipelineRasterizationStateCreateInfo rasterizer{};
			rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
			rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
			rasterizer.cullMode = VK_CULL_MODE_NONE;
			rasterizer.frontFace = VK_FRONT_FACE_CLOCKWISE;
			rasterizer.lineWidth = 1.0F;

			VkPipelineMultisampleStateCreateInfo multisampling{};
			multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
			multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

			VkPipelineDepthStencilStateCreateInfo depthStencil{};
			depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
			depthStencil.depthTestEnable = VK_TRUE;
			depthStencil.depthWriteEnable = VK_TRUE;
			depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;

			VkPipelineColorBlendAttachmentState blendAttachment{};
			blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
			                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
			VkPipelineColorBlendStateCreateInfo colorBlending{};
			colorBlending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
			colorBlending.attachmentCount = 1;
			colorBlending.pAttachments = &blendAttachment;

			std::array<VkDynamicState, 2> dynamicStates = {VK_DYNAMIC_STATE_VIEWPORT,
			                                               VK_DYNAMIC_STATE_SCISSOR};
			VkPipelineDynamicStateCreateInfo dynamicState{};
			dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
			dynamicState.dynamicStateCount = (uint32_t)dynamicStates.size();
			dynamicState.pDynamicStates = dynamicStates.data();

			VkGraphicsPipelineCreateInfo pipelineInfo{};
			pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
			pipelineInfo.stageCount = (uint32_t)stages.size();
			pipelineInfo.pStages = stages.data();
			pipelineInfo.pVertexInputState = &vertexInput;
			pipelineInfo.pInputAssemblyState = &inputAssembly;
			pipelineInfo.pViewportState = &viewportState;
			pipelineInfo.pRasterizationState = &rasterizer;
			pipelineInfo.pMultisampleState = &multisampling;
			pipelineInfo.pDepthStencilState = &depthStencil;
			pipelineInfo.pColorBlendState = &colorBlending;
			pipelineInfo.pDynamicState = &dynamicState;
			pipelineInfo.layout = pipelineLayout;
			pipelineInfo.renderPass = renderPass;

			VkResult result = vkCreateGraphicsPipelines(vkDevice, renderer.GetPipelineCache(), 1,
			                                            &pipelineInfo, nullptr, &pipeline);

			// The outline's copies: pushed back by how steep they are too, as
			// GL's polygon offset pushes its lines, so that a face seen edge on
			// does not show through the faces beside it
			if (result == VK_SUCCESS) {
				rasterizer.depthBiasEnable = VK_TRUE;
				rasterizer.depthBiasSlopeFactor = 2.0F;
				result = vkCreateGraphicsPipelines(vkDevice, renderer.GetPipelineCache(), 1,
				                                   &pipelineInfo, nullptr, &outlinePipeline);
			}
			vkDestroyShaderModule(vkDevice, vertModule, nullptr);
			vkDestroyShaderModule(vkDevice, fragModule, nullptr);
			if (result != VK_SUCCESS)
				SPRaise("Failed to create the model overlay pipeline (error code: %d)", result);
		}

		bool VulkanModelOverlayRenderer::PrepareAtlas() {
			if (descriptorSet != VK_NULL_HANDLE)
				return true;

			Handle<client::IImage> img = renderer.RegisterImage("Textures/AmbientOcclusion.png");
			auto* wrapper = dynamic_cast<VulkanImageWrapper*>(img.GetPointerOrNull());
			if (!wrapper || !wrapper->GetVulkanImage()) {
				SPLog("Warning: failed to load Textures/AmbientOcclusion.png for model overlays");
				return false;
			}
			ambientOcclusionAtlas = Handle<VulkanImage>(wrapper->GetVulkanImage());

			VkDescriptorSetAllocateInfo allocInfo{};
			allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
			allocInfo.descriptorPool = descriptorPool;
			allocInfo.descriptorSetCount = 1;
			allocInfo.pSetLayouts = &descriptorSetLayout;
			if (vkAllocateDescriptorSets(device->GetDevice(), &allocInfo, &descriptorSet) !=
			    VK_SUCCESS) {
				descriptorSet = VK_NULL_HANDLE;
				return false;
			}

			VkDescriptorImageInfo imageInfo{};
			imageInfo.sampler = ambientOcclusionAtlas->GetSampler();
			imageInfo.imageView = ambientOcclusionAtlas->GetImageView();
			imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			VkWriteDescriptorSet write{};
			write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			write.dstSet = descriptorSet;
			write.dstBinding = 0;
			write.descriptorCount = 1;
			write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			write.pImageInfo = &imageInfo;
			vkUpdateDescriptorSets(device->GetDevice(), 1, &write, 0, nullptr);
			return true;
		}

		std::unique_ptr<VulkanModelOverlayRenderer::Target>
		VulkanModelOverlayRenderer::TakeTarget(uint32_t width, uint32_t height) {
			for (auto it = freeTargets.begin(); it != freeTargets.end(); ++it) {
				if ((*it)->width == width && (*it)->height == height) {
					std::unique_ptr<Target> target = std::move(*it);
					freeTargets.erase(it);
					return target;
				}
			}

			std::unique_ptr<Target> target(new Target());
			target->vkDevice = device->GetDevice();
			target->width = width;
			target->height = height;
			target->color = Handle<VulkanImage>(
			  new VulkanImage(device, width, height, kColorFormat, VK_IMAGE_TILING_OPTIMAL,
			                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
			                  VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
			  false);
			// One target pixel to a screen pixel
			target->color->CreateSampler(VK_FILTER_NEAREST, VK_FILTER_NEAREST,
			                             VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
			target->depth = Handle<VulkanImage>(
			  new VulkanImage(device, width, height, depthFormat, VK_IMAGE_TILING_OPTIMAL,
			                  VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
			                  VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
			  false);

			std::array<VkImageView, 2> views = {target->color->GetImageView(),
			                                    target->depth->GetImageView()};
			VkFramebufferCreateInfo framebufferInfo{};
			framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
			framebufferInfo.renderPass = renderPass;
			framebufferInfo.attachmentCount = (uint32_t)views.size();
			framebufferInfo.pAttachments = views.data();
			framebufferInfo.width = width;
			framebufferInfo.height = height;
			framebufferInfo.layers = 1;
			if (vkCreateFramebuffer(device->GetDevice(), &framebufferInfo, nullptr,
			                        &target->framebuffer) != VK_SUCCESS)
				SPRaise("Failed to create a model overlay framebuffer");
			return target;
		}

		VulkanModelOverlayRenderer::Placement
		VulkanModelOverlayRenderer::Add(VulkanOptimizedVoxelModel& model,
		                                const client::ModelOverlayParam& param, bool outline,
		                                bool physicalLighting) {
			SPADES_MARK_FUNCTION();

			if (model.GetIndexCount() == 0 || !PrepareAtlas())
				return {};

			const float screenWidth = renderer.ScreenWidth();
			const float screenHeight = renderer.ScreenHeight();
			const float pixelRatio = renderer.ScreenPixelRatio();
			if (screenWidth <= 0.0F || screenHeight <= 0.0F)
				return {};

			// Where the model lands on screen: overlay X and Z of its box's corners
			const Matrix4& m = param.matrix;
			const AABB3 box = model.GetBoundingBox();
			float minX = std::numeric_limits<float>::infinity(), maxX = -minX;
			float minY = minX, maxY = -minX;
			for (int i = 0; i < 8; ++i) {
				const float x = (i & 1) ? box.max.x : box.min.x;
				const float y = (i & 2) ? box.max.y : box.min.y;
				const float z = (i & 4) ? box.max.z : box.min.z;
				const float sx = m.m[0] * x + m.m[4] * y + m.m[8] * z + m.m[12];
				const float sy = m.m[2] * x + m.m[6] * y + m.m[10] * z + m.m[14];
				minX = std::min(minX, sx);
				maxX = std::max(maxX, sx);
				minY = std::min(minY, sy);
				maxY = std::max(maxY, sy);
			}

			// A pixel's room around it, two for the outline, in whole screen pixels
			const float pad = (outline ? 2.0F : 1.0F) / pixelRatio;
			const float x0 = std::floor(std::max(minX - pad, 0.0F) * pixelRatio) / pixelRatio;
			const float y0 = std::floor(std::max(minY - pad, 0.0F) * pixelRatio) / pixelRatio;
			const float x1 = std::min(maxX + pad, screenWidth);
			const float y1 = std::min(maxY + pad, screenHeight);
			if (!(x1 > x0 && y1 > y0))
				return {};
			const VkExtent2D extent = device->GetSwapchainExtent();
			const uint32_t width =
			  std::min((uint32_t)std::ceil((x1 - x0) * pixelRatio), std::max(extent.width, 1u));
			const uint32_t height =
			  std::min((uint32_t)std::ceil((y1 - y0) * pixelRatio), std::max(extent.height, 1u));
			if (width == 0 || height == 0)
				return {};

			Job job;
			job.width = width;
			job.height = height;
			job.outline = outline;

			// Overlay space to the target's clip space, as GL's to the screen's:
			// X and Z across and down the target, -Y away into the depth
			const float w = (float)width / pixelRatio;
			const float h = (float)height / pixelRatio;
			const float kx = 2.0F / w;
			const float ky = 2.0F / h;
			const float kz = -0.5F / kOverlayDepthRange;
			float* clip = job.constants.clipMatrix;
			for (int c = 0; c < 4; ++c) {
				clip[c * 4 + 0] = kx * m.m[c * 4 + 0];
				clip[c * 4 + 1] = ky * m.m[c * 4 + 2];
				clip[c * 4 + 2] = kz * m.m[c * 4 + 1];
				clip[c * 4 + 3] = 0.0F;
			}
			clip[12] -= kx * x0 + 1.0F;
			clip[13] -= ky * y0 + 1.0F;
			clip[14] += 0.5F;
			clip[15] = 1.0F;

			const Vector3 axes[3] = {m.GetAxis(0), m.GetAxis(1), m.GetAxis(2)};
			const Vector3 origin = model.GetOrigin();
			float* axisRows[3] = {job.constants.axisX, job.constants.axisY, job.constants.axisZ};
			for (int i = 0; i < 3; ++i) {
				axisRows[i][0] = axes[i].x;
				axisRows[i][1] = axes[i].y;
				axisRows[i][2] = axes[i].z;
			}
			job.constants.axisX[3] = origin.x;
			job.constants.axisY[3] = origin.y;
			job.constants.axisZ[3] = origin.z;
			job.constants.customColorMode[0] = param.customColor.x;
			job.constants.customColorMode[1] = param.customColor.y;
			job.constants.customColorMode[2] = param.customColor.z;
			job.constants.customColorMode[3] =
			  (float)(physicalLighting ? ModeLitPhysically : ModeLit);

			// The outline's copies go two voxels back, so that the model hides
			// them but where they stick out past an edge of it or over a part
			// well behind it, as GL's lines of the back faces do
			const float voxel = (axes[0].GetLength() + axes[1].GetLength() + axes[2].GetLength()) / 3.0F;
			job.outlineDepthBias = 2.0F * voxel * 0.5F / kOverlayDepthRange;

			std::unique_ptr<Target> target = TakeTarget(RoundUp(width), RoundUp(height));
			target->model = Handle<VulkanOptimizedVoxelModel>(&model);
			job.target = target.get();
			Placement placement;
			placement.image = target->color;
			placement.rect = AABB2(x0, y0, w, h);
			placement.texelSize = MakeVector2((float)width, (float)height);
			pendingTargets.push_back(std::move(target));
			jobs.push_back(job);
			return placement;
		}

		void VulkanModelOverlayRenderer::Record(VkCommandBuffer commandBuffer, uint32_t imageIndex) {
			SPADES_MARK_FUNCTION();

			// What this image's last frame drew is done with, the image being drawn
			// again (VulkanRenderer::WaitForImageInFlight)
			if (imageIndex >= inFlightTargets.size())
				inFlightTargets.resize(imageIndex + 1);
			for (auto& target : inFlightTargets[imageIndex]) {
				target->model = Handle<VulkanOptimizedVoxelModel>();
				freeTargets.push_back(std::move(target));
			}
			inFlightTargets[imageIndex].clear();
			if (freeTargets.size() > kMaxFreeTargets)
				freeTargets.erase(freeTargets.begin(),
				                  freeTargets.begin() + (freeTargets.size() - kMaxFreeTargets));

			for (const Job& job : jobs) {
				Target& target = *job.target;

				std::array<VkClearValue, 2> clearValues{};
				clearValues[0].color = {{0.0F, 0.0F, 0.0F, 0.0F}};
				clearValues[1].depthStencil = {1.0F, 0};
				VkRenderPassBeginInfo beginInfo{};
				beginInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
				beginInfo.renderPass = renderPass;
				beginInfo.framebuffer = target.framebuffer;
				beginInfo.renderArea.extent = {target.width, target.height};
				beginInfo.clearValueCount = (uint32_t)clearValues.size();
				beginInfo.pClearValues = clearValues.data();
				vkCmdBeginRenderPass(commandBuffer, &beginInfo, VK_SUBPASS_CONTENTS_INLINE);

				VkViewport viewport{0.0F, 0.0F, (float)job.width, (float)job.height, 0.0F, 1.0F};
				VkRect2D scissor{{0, 0}, {job.width, job.height}};
				vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
				vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
				vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
				                  job.outline ? outlinePipeline : pipeline);
				vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
				                        pipelineLayout, 0, 1, &descriptorSet, 0, nullptr);
				target.model->BindGeometry(commandBuffer);
				const uint32_t indexCount = target.model->GetIndexCount();
				const VkShaderStageFlags stages =
				  VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

				if (job.outline) {
					// As GL's two-pixel lines of the back faces: the model in black,
					// a pixel off every way, behind it
					OverlayConstants constants = job.constants;
					constants.customColorMode[3] = (float)ModeOutline;
					constants.clipMatrix[14] += job.outlineDepthBias;
					const float dx = 2.0F / (float)job.width;
					const float dy = 2.0F / (float)job.height;
					for (int oy = -1; oy <= 1; ++oy) {
						for (int ox = -1; ox <= 1; ++ox) {
							if (ox == 0 && oy == 0)
								continue;
							OverlayConstants shifted = constants;
							shifted.clipMatrix[12] += dx * (float)ox;
							shifted.clipMatrix[13] += dy * (float)oy;
							vkCmdPushConstants(commandBuffer, pipelineLayout, stages, 0,
							                   sizeof(shifted), &shifted);
							vkCmdDrawIndexed(commandBuffer, indexCount, 1, 0, 0, 0);
						}
					}
				}

				if (job.outline)
					vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
				vkCmdPushConstants(commandBuffer, pipelineLayout, stages, 0,
				                   sizeof(job.constants), &job.constants);
				vkCmdDrawIndexed(commandBuffer, indexCount, 1, 0, 0, 0);

				vkCmdEndRenderPass(commandBuffer);
			}

			jobs.clear();
			inFlightTargets[imageIndex] = std::move(pendingTargets);
			pendingTargets.clear();
		}

		void VulkanModelOverlayRenderer::Discard() {
			jobs.clear();
			for (auto& target : pendingTargets) {
				target->model = Handle<VulkanOptimizedVoxelModel>();
				freeTargets.push_back(std::move(target));
			}
			pendingTargets.clear();
		}
	} // namespace draw
} // namespace spades
