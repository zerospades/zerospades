/*
 Copyright (c) 2026 Fran6nd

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

#include "VulkanCavityOutlineFilter.h"
#include "VulkanPushConstants.h"
#include "VulkanFramebufferManager.h"
#include "VulkanImage.h"
#include "VulkanRenderer.h"
#include <Client/SceneDefinition.h>
#include <Core/Debug.h>
#include <Core/Exception.h>
#include <Core/FileManager.h>
#include <Core/Math.h>
#include <Gui/SDLVulkanDevice.h>
#include <algorithm>
#include <cstring>

namespace spades {
	namespace draw {

		namespace {
			// How dark an edge is at its peak: black. Outlines are either on or
			// off (r_outlines), and look the same to every player.
			constexpr float kStrength = 1.0F;
			// The depth jump an edge takes, as a share of the nearest tap's
			// depth: 5%, for voxel-sized steps at the usual viewing distances
			constexpr float kRelativeThreshold = 0.05F;
		} // namespace

		// Push constants. Matches CavityOutline.vk.fs layout exactly.
		struct CavityPushConstants {
			float invViewport[4];           // xy = 1/size, z = parallel projection, w = spare the water
			float zNearFarFogStrength[4];   // x=zNear, y=zFar, z=fogDistance, w=strength
			float thresholds[4];            // x=relative depth threshold
			float rayX[4];                  // the inverse projection-view's column 0
			float rayY[4];                  // ... column 1
			float rayW[4];                  // ... column 2 at NDC z 0.5, plus column 3
			float eye[4];
			float front[4];
		};
		static_assert(sizeof(CavityPushConstants) <= kPortablePushConstantsSize,
		              "push constants must fit the 128 bytes every device has (VulkanPushConstants.h)");

		VulkanCavityOutlineFilter::VulkanCavityOutlineFilter(VulkanRenderer& r)
		    : renderer(r), device(r.GetDevice()) {
			SPADES_MARK_FUNCTION();

			for (int i = 0; i < MAX_FRAME_SLOTS; ++i)
				perFrameDescPool[i] = VK_NULL_HANDLE;

			InitDescriptorSetLayout();
			InitPipeline();
			InitDescriptorPools();

			noWaves = Handle<VulkanImage>(
			  new VulkanImage(device, 1, 1, 2, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL,
			                  VK_IMAGE_USAGE_SAMPLED_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
			  false);
			noWaves->CreateSampler();
		}

		void VulkanCavityOutlineFilter::Prepare(VkCommandBuffer cmd) {
			if (noWavesReady)
				return;
			// Never read: only its layout has to be right
			noWaves->TransitionLayout(cmd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0,
			                          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
			                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
			noWavesReady = true;
		}

		VulkanCavityOutlineFilter::~VulkanCavityOutlineFilter() {
			SPADES_MARK_FUNCTION();

			VkDevice dev = device->GetDevice();

			for (int i = 0; i < MAX_FRAME_SLOTS; ++i) {
				if (perFrameDescPool[i] != VK_NULL_HANDLE)
					vkDestroyDescriptorPool(dev, perFrameDescPool[i], nullptr);
			}

			if (cavityPipeline != VK_NULL_HANDLE) vkDestroyPipeline(dev, cavityPipeline, nullptr);
			if (cavityLayout   != VK_NULL_HANDLE) vkDestroyPipelineLayout(dev, cavityLayout, nullptr);
			if (texturesDSL    != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(dev, texturesDSL, nullptr);
		}

		void VulkanCavityOutlineFilter::InitDescriptorSetLayout() {
			VkDevice dev = device->GetDevice();

			VkDescriptorSetLayoutBinding bindings[kNumBindings]{};
			for (uint32_t i = 0; i < kNumBindings; ++i) {
				bindings[i].binding         = i;
				bindings[i].descriptorCount = 1;
				bindings[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				bindings[i].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
			}

			VkDescriptorSetLayoutCreateInfo info{};
			info.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
			info.bindingCount = kNumBindings;
			info.pBindings    = bindings;

			if (vkCreateDescriptorSetLayout(dev, &info, nullptr, &texturesDSL) != VK_SUCCESS)
				SPRaise("Failed to create cavity outline descriptor set layout");
		}

		VkShaderModule VulkanCavityOutlineFilter::LoadSPIRV(const char* path) {
			std::string data = FileManager::ReadAllBytes(path);
			std::vector<uint32_t> code(data.size() / sizeof(uint32_t));
			std::memcpy(code.data(), data.data(), data.size());

			VkShaderModuleCreateInfo info{};
			info.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
			info.codeSize = data.size();
			info.pCode    = code.data();

			VkShaderModule mod;
			if (vkCreateShaderModule(device->GetDevice(), &info, nullptr, &mod) != VK_SUCCESS)
				SPRaise("Failed to create shader module: %s", path);
			return mod;
		}

		void VulkanCavityOutlineFilter::InitPipeline() {
			VkDevice         dev   = device->GetDevice();
			VkPipelineCache  cache = renderer.GetPipelineCache();

			// Reuse the shared fullscreen-triangle vertex shader; the cavity
			// fragment shader does all the per-pixel work.
			VkShaderModule vs = LoadSPIRV("Shaders/Vulkan/PostFilters/PassThrough.vk.vs.spv");
			VkShaderModule fs = LoadSPIRV("Shaders/Vulkan/PostFilters/CavityOutline.vk.fs.spv");

			VkPushConstantRange pcr{};
			pcr.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
			pcr.offset     = 0;
			pcr.size       = sizeof(CavityPushConstants);

			VkPipelineLayoutCreateInfo li{};
			li.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
			li.setLayoutCount         = 1;
			li.pSetLayouts            = &texturesDSL;
			li.pushConstantRangeCount = 1;
			li.pPushConstantRanges    = &pcr;
			if (vkCreatePipelineLayout(dev, &li, nullptr, &cavityLayout) != VK_SUCCESS)
				SPRaise("Failed to create cavity outline pipeline layout");

			VkPipelineVertexInputStateCreateInfo vertexInput{};
			vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

			VkPipelineInputAssemblyStateCreateInfo ia{};
			ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
			ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

			VkPipelineViewportStateCreateInfo vp{};
			vp.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
			vp.viewportCount = 1;
			vp.scissorCount  = 1;

			VkPipelineRasterizationStateCreateInfo rs{};
			rs.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
			rs.polygonMode = VK_POLYGON_MODE_FILL;
			rs.cullMode    = VK_CULL_MODE_NONE;
			rs.lineWidth   = 1.0f;

			VkPipelineMultisampleStateCreateInfo ms{};
			ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
			ms.rasterizationSamples = renderer.GetFramebufferManager()->GetSampleCount();

			VkPipelineDepthStencilStateCreateInfo dss{};
			dss.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

			VkDynamicState dynArr[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
			VkPipelineDynamicStateCreateInfo dyn{};
			dyn.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
			dyn.dynamicStateCount = 2;
			dyn.pDynamicStates    = dynArr;

			// Towards black by the shader's alpha: the scene times (1 - alpha),
			// its alpha kept
			VkPipelineColorBlendAttachmentState darken{};
			darken.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
			                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
			darken.blendEnable = VK_TRUE;
			darken.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
			darken.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
			darken.colorBlendOp = VK_BLEND_OP_ADD;
			darken.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
			darken.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
			darken.alphaBlendOp = VK_BLEND_OP_ADD;

			VkPipelineColorBlendStateCreateInfo blend{};
			blend.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
			blend.attachmentCount = 1;
			blend.pAttachments    = &darken;

			VkPipelineShaderStageCreateInfo stages[2]{};
			stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
			              VK_SHADER_STAGE_VERTEX_BIT,   vs, "main", nullptr};
			stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
			              VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};

			VkGraphicsPipelineCreateInfo pi{};
			pi.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
			pi.stageCount          = 2;
			pi.pStages             = stages;
			pi.pVertexInputState   = &vertexInput;
			pi.pInputAssemblyState = &ia;
			pi.pViewportState      = &vp;
			pi.pRasterizationState = &rs;
			pi.pMultisampleState   = &ms;
			pi.pDepthStencilState  = &dss;
			pi.pColorBlendState    = &blend;
			pi.pDynamicState       = &dyn;
			pi.layout              = cavityLayout;
			pi.renderPass          = renderer.GetFramebufferManager()->GetSpriteRenderPass();
			pi.subpass             = 0;

			if (vkCreateGraphicsPipelines(dev, cache, 1, &pi, nullptr, &cavityPipeline) != VK_SUCCESS)
				SPRaise("Failed to create cavity outline pipeline");

			vkDestroyShaderModule(dev, vs, nullptr);
			vkDestroyShaderModule(dev, fs, nullptr);
		}

		void VulkanCavityOutlineFilter::InitDescriptorPools() {
			VkDevice dev = device->GetDevice();

			// A set a frame slot, of every binding
			constexpr uint32_t kMaxSets = 1;
			VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			                          kMaxSets * kNumBindings};
			VkDescriptorPoolCreateInfo info{};
			info.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
			info.poolSizeCount = 1;
			info.pPoolSizes    = &size;
			info.maxSets       = kMaxSets;

			for (int i = 0; i < MAX_FRAME_SLOTS; ++i) {
				if (vkCreateDescriptorPool(dev, &info, nullptr, &perFrameDescPool[i]) != VK_SUCCESS)
					SPRaise("Failed to create cavity outline descriptor pool");
			}
		}

		void VulkanCavityOutlineFilter::Draw(VkCommandBuffer cmd, VulkanImage* waves,
		                                     int waveLevel) {
			SPADES_MARK_FUNCTION();

			const int frameSlot = static_cast<int>(renderer.GetCurrentFrameIndex());
			VkDevice dev = device->GetDevice();
			vkResetDescriptorPool(dev, perFrameDescPool[frameSlot], 0);

			const client::SceneDefinition& def = renderer.GetSceneDef();
			const uint32_t rw = static_cast<uint32_t>(renderer.GetRenderWidth());
			const uint32_t rh = static_cast<uint32_t>(renderer.GetRenderHeight());

			CavityPushConstants pc{};
			pc.invViewport[0] = 1.0F / static_cast<float>(rw);
			pc.invViewport[1] = 1.0F / static_cast<float>(rh);
			// How the depth is to be read back: see `linearise` in the shader
			pc.invViewport[2] = def.orthogonal ? 1.0F : 0.0F;
			// The view rays the water test follows are a frustum's
			pc.invViewport[3] = def.orthogonal ? 0.0F : 1.0F;

			pc.zNearFarFogStrength[0] = def.zNear;
			pc.zNearFarFogStrength[1] = def.zFar;
			pc.zNearFarFogStrength[2] = renderer.GetFogDistance();
			pc.zNearFarFogStrength[3] = kStrength;
			pc.thresholds[0] = kRelativeThreshold;
			if (!waves)
				waveLevel = 0;
			pc.thresholds[1] = static_cast<float>(waveLevel);
			VulkanImage& waveImage = waves ? *waves : *noWaves;

			const Matrix4 inverse = renderer.GetProjectionViewMatrix().Inversed();
			for (int i = 0; i < 4; ++i) {
				pc.rayX[i] = inverse.m[0 * 4 + i];
				pc.rayY[i] = inverse.m[1 * 4 + i];
				pc.rayW[i] = inverse.m[2 * 4 + i] * 0.5F + inverse.m[3 * 4 + i];
			}
			pc.eye[0] = def.viewOrigin.x;
			pc.eye[1] = def.viewOrigin.y;
			pc.eye[2] = def.viewOrigin.z;
			pc.front[0] = def.viewAxis[2].x;
			pc.front[1] = def.viewAxis[2].y;
			pc.front[2] = def.viewAxis[2].z;

			VulkanFramebufferManager& fbm = *renderer.GetFramebufferManager();
			Handle<VulkanImage> depthImg = fbm.GetResolvedDepthImage();
			Handle<VulkanImage> stencilImg = fbm.GetResolvedStencilImage();

			VkDescriptorSetAllocateInfo ai{};
			ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
			ai.descriptorPool     = perFrameDescPool[frameSlot];
			ai.descriptorSetCount = 1;
			ai.pSetLayouts        = &texturesDSL;
			VkDescriptorSet set;
			if (vkAllocateDescriptorSets(dev, &ai, &set) != VK_SUCCESS)
				SPRaise("Failed to allocate cavity outline descriptor set");

			VkDescriptorImageInfo imgs[kNumBindings]{
			    {depthImg->GetSampler(), depthImg->GetImageView(),
			     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
			    {stencilImg->GetSampler(), stencilImg->GetImageView(),
			     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
			    {waveImage.GetSampler(), waveImage.GetImageView(),
			     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
			};
			VkWriteDescriptorSet writes[kNumBindings]{};
			for (uint32_t i = 0; i < kNumBindings; ++i) {
				writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				writes[i].dstSet          = set;
				writes[i].dstBinding      = i;
				writes[i].descriptorCount = 1;
				writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				writes[i].pImageInfo      = &imgs[i];
			}
			vkUpdateDescriptorSets(dev, kNumBindings, writes, 0, nullptr);

			// The taps are found from the fragment's own position, so the way
			// up of the viewport does not matter
			VkViewport viewport{0.0f, 0.0f, (float)rw, (float)rh, 0.0f, 1.0f};
			VkRect2D   scissor{{0, 0}, {rw, rh}};
			vkCmdSetViewport(cmd, 0, 1, &viewport);
			vkCmdSetScissor(cmd, 0, 1, &scissor);

			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, cavityPipeline);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
			                        cavityLayout, 0, 1, &set, 0, nullptr);
			vkCmdPushConstants(cmd, cavityLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
			                   0, sizeof(pc), &pc);
			vkCmdDraw(cmd, 3, 1, 0, 0);
		}

	} // namespace draw
} // namespace spades
