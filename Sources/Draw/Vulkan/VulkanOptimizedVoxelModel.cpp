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

#include "VulkanOptimizedVoxelModel.h"
#include "VulkanGraphicsPipeline.h"
#include "VulkanShaderModule.h"
#include "VulkanMapLighting.h"
#include "VulkanSettings.h"
#include "VulkanSpirvCache.h"
#include "VulkanRenderer.h"
#include "VulkanMapRenderer.h"
#include "VulkanSceneStencil.h"
#include "VulkanShadowMapRenderer.h"
#include "VulkanBuffer.h"
#include "VulkanImage.h"
#include "VulkanImageWrapper.h"
#include "VulkanSceneLights.h"
#include <Gui/SDLVulkanDevice.h>
#include <Core/Bitmap.h>
#include <Core/BitmapAtlasGenerator.h>
#include <Core/Debug.h>
#include <Core/Exception.h>
#include <Core/FileManager.h>
#include <Core/Settings.h>
#include <Core/IStream.h>
#include <array>
#include <cstddef>
#include <map>

namespace spades {
	namespace draw {
		// Initialize static members
		VulkanOptimizedVoxelModel::PipelineCache VulkanOptimizedVoxelModel::sharedPipeline;

		void VulkanOptimizedVoxelModel::GetVertexInput(
		  VkVertexInputBindingDescription& binding,
		  std::array<VkVertexInputAttributeDescription, 5>& attributes) {
			binding = {};
			attributes = {};
			binding.binding = 0;
			binding.stride = sizeof(Vertex);
			binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

			// Position (location 0)
			attributes[0].binding = 0;
			attributes[0].location = 0;
			attributes[0].format = VK_FORMAT_R16G16B16A16_UINT;
			attributes[0].offset = offsetof(Vertex, x);

			// Color (location 1)
			attributes[1].binding = 0;
			attributes[1].location = 1;
			attributes[1].format = VK_FORMAT_R8G8B8A8_UINT;
			attributes[1].offset = offsetof(Vertex, colorR);

			// Normal (location 2)
			attributes[2].binding = 0;
			attributes[2].location = 2;
			attributes[2].format = VK_FORMAT_R8G8B8A8_SINT;
			attributes[2].offset = offsetof(Vertex, nx);

			// aoX (location 3) and aoY (location 4) are the fourth bytes of the
			// colour's and the normal's words. They live on separate non-adjacent
			// offsets so we bind them as two R8_UINT attributes rather than one
			// packed R8G8.
			attributes[3].binding = 0;
			attributes[3].location = 3;
			attributes[3].format = VK_FORMAT_R8_UINT;
			attributes[3].offset = offsetof(Vertex, aoX);

			attributes[4].binding = 0;
			attributes[4].location = 4;
			attributes[4].format = VK_FORMAT_R8_UINT;
			attributes[4].offset = offsetof(Vertex, aoY);
		}

		bool VulkanOptimizedVoxelModel::BindGeometry(VkCommandBuffer commandBuffer) {
			if (!vertexBuffer || !indexBuffer || numIndices == 0)
				return false;
			VkBuffer vb = vertexBuffer->GetBuffer();
			VkDeviceSize offsets[] = {0};
			vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vb, offsets);
			vkCmdBindIndexBuffer(commandBuffer, indexBuffer->GetBuffer(), 0, VK_INDEX_TYPE_UINT32);
			return true;
		}

		void VulkanOptimizedVoxelModel::PreloadShaders(VulkanRenderer& renderer) {
			SPADES_MARK_FUNCTION();
			SPLog("Preloading Vulkan model shaders");

			if ((int)renderer.GetSettings().r_physicalLighting != 0) {
				SpirvCache::Preload({"Shaders/Vulkan/BasicModelVertexColorPhys.vert.spv",
				                     "Shaders/Vulkan/BasicModelVertexColorPhys.frag.spv",
				                     "Shaders/Vulkan/BasicModelVertexColorPhysGhost.frag.spv",
			                     "Shaders/Vulkan/ModelDepthPhys.frag.spv"});
			} else {
				SpirvCache::Preload({"Shaders/Vulkan/BasicModelVertexColor.vert.spv",
				                     "Shaders/Vulkan/BasicModelVertexColor.frag.spv",
				                     "Shaders/Vulkan/BasicModelVertexColorGhost.frag.spv",
			                     "Shaders/Vulkan/ModelDepth.frag.spv"});
			}
			SpirvCache::Preload({"Shaders/Vulkan/ModelShadowMap.vert.spv",
			                     "Shaders/Vulkan/ShadowMap.frag.spv",
			                     "Shaders/Vulkan/ModelXRay.vert.spv",
			                     "Shaders/Vulkan/ModelXRay.frag.spv"});
		}

		void VulkanOptimizedVoxelModel::PipelineCache::Destroy(VkDevice device) {
			for (VkPipeline* p :
			     {&pipeline, &mirroredPipeline, &depthPipeline, &mirroredDepthPipeline,
			      &shadowMapPipeline, &ghostDepthPipeline, &mirroredGhostDepthPipeline,
			      &ghostColorPipeline, &mirroredGhostColorPipeline, &xrayPipeline,
			      &mirroredXRayPipeline}) {
				if (*p != VK_NULL_HANDLE)
					vkDestroyPipeline(device, *p, nullptr);
				*p = VK_NULL_HANDLE;
			}
			for (VkPipelineLayout* l : {&xrayPipelineLayout, &pipelineLayout, &shadowMapPipelineLayout}) {
				if (*l != VK_NULL_HANDLE)
					vkDestroyPipelineLayout(device, *l, nullptr);
				*l = VK_NULL_HANDLE;
			}
		}

		void VulkanOptimizedVoxelModel::InvalidateSharedPipeline(gui::SDLVulkanDevice* device) {
			SPADES_MARK_FUNCTION();

			if (!device)
				return;

			// Layouts may exist without the main pipeline: all of it goes
			const bool hadPipeline = sharedPipeline.pipeline != VK_NULL_HANDLE;
			sharedPipeline.Destroy(device->GetDevice());
			if (hadPipeline)
				SPLog("Invalidated shared voxel model pipeline cache");
		}

		VulkanOptimizedVoxelModel::VulkanOptimizedVoxelModel(VoxelModel* m, VulkanRenderer& r)
		    : Resource(*r.GetDevice()),
		      renderer(r),
		      device(r.GetDevice()),
		      descriptorPool(VK_NULL_HANDLE),
		      numIndices(0) {
			SPADES_MARK_FUNCTION();

			BuildVertices(m);

			// Create vertex buffer
			if (!vertices.empty()) {
				size_t vertexBufferSize = vertices.size() * sizeof(Vertex);
				vertexBuffer = Handle<VulkanBuffer>::New(
				    device, vertexBufferSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
				    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

				void* data = vertexBuffer->Map();
				memcpy(data, vertices.data(), vertexBufferSize);
				vertexBuffer->Unmap();
			}

			// Create index buffer
			if (!indices.empty()) {
				size_t indexBufferSize = indices.size() * sizeof(uint32_t);
				indexBuffer = Handle<VulkanBuffer>::New(
				    device, indexBufferSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
				    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

				void* data = indexBuffer->Map();
				memcpy(data, indices.data(), indexBufferSize);
				indexBuffer->Unmap();
			}

			origin = m->GetOrigin();
			origin -= 0.5F; // (0,0,0) is center of voxel (0,0,0)

			dimensions.x = m->GetWidth();
			dimensions.y = m->GetHeight();
			dimensions.z = m->GetDepth();

			Vector3 minPos = {0, 0, 0};
			Vector3 maxPos = MakeVector3(dimensions);
			minPos += origin;
			maxPos += origin;
			Vector3 maxDiff = {
			    std::max(fabsf(minPos.x), fabsf(maxPos.x)),
			    std::max(fabsf(minPos.y), fabsf(maxPos.y)),
			    std::max(fabsf(minPos.z), fabsf(maxPos.z))
			};
			radius = maxDiff.GetLength();

			boundingBox.min = minPos;
			boundingBox.max = maxPos;

			// Clean up CPU-side data
			numIndices = (unsigned int)indices.size();
			std::vector<Vertex>().swap(vertices);
			std::vector<uint32_t>().swap(indices);
		}

		VulkanOptimizedVoxelModel::~VulkanOptimizedVoxelModel() {
			SPADES_MARK_FUNCTION();
			ReleaseDeviceObjects();
		}

		void VulkanOptimizedVoxelModel::ReleaseDeviceObjects() {
			// The pipelines the models share are the renderer's to end, on a
			// change of map and when it shuts down: a model may outlive it.
			if (descriptorPool != VK_NULL_HANDLE)
				vkDestroyDescriptorPool(device->GetDevice(), descriptorPool, nullptr);
			descriptorPool = VK_NULL_HANDLE;
		}

		void VulkanOptimizedVoxelModel::GenerateTexture() {
			SPADES_MARK_FUNCTION();

			if (bmps.empty()) {
				return;
			}

			// Since we're using vertex colors, we don't need texture atlas
			// Just release the bitmaps and clear the index
			for (size_t i = 0; i < bmps.size(); i++)
				bmps[i]->Release();
			bmps.clear();

			std::vector<uint16_t>().swap(bmpIndex);

			// Create a white placeholder texture for compatibility
			Handle<Bitmap> bmp(new Bitmap(1, 1), false);
			bmp->SetPixel(0, 0, 0xFFFFFFFF);

			// Create Vulkan texture from bitmap
			Handle<client::IImage> imgHandle = renderer.CreateImage(*bmp);

			// Get VulkanImage from the IImage (unwrap from VulkanImageWrapper if needed)
			VulkanImageWrapper* wrapper = dynamic_cast<VulkanImageWrapper*>(imgHandle.GetPointerOrNull());
			if (wrapper) {
				image = Handle<VulkanImage>(wrapper->GetVulkanImage());
			} else {
				image = imgHandle.Cast<VulkanImage>();
			}
		}

		uint8_t VulkanOptimizedVoxelModel::calcAOID(VoxelModel* m, int x, int y, int z,
		                                            int ux, int uy, int uz, int vx, int vy, int vz) {
			int v = 0;
			if (m->IsSolid(x - ux, y - uy, z - uz))
				v |= 1;
			if (m->IsSolid(x + ux, y + uy, z + uz))
				v |= 1 << 1;
			if (m->IsSolid(x - vx, y - vy, z - vz))
				v |= 1 << 2;
			if (m->IsSolid(x + vx, y + vy, z + vz))
				v |= 1 << 3;
			if (m->IsSolid(x - ux + vx, y - uy + vy, z - uz + vz))
				v |= 1 << 4;
			if (m->IsSolid(x - ux - vx, y - uy - vy, z - uz - vz))
				v |= 1 << 5;
			if (m->IsSolid(x + ux + vx, y + uy + vy, z + uz + vz))
				v |= 1 << 6;
			if (m->IsSolid(x + ux - vx, y + uy - vy, z + uz - vz))
				v |= 1 << 7;
			return (uint8_t)v;
		}

		void VulkanOptimizedVoxelModel::BuildVertices(VoxelModel* m) {
			SPADES_MARK_FUNCTION();

			// Use vertex colors instead of textures for simplicity and performance
			int w = m->GetWidth();
			int h = m->GetHeight();
			int d = m->GetDepth();

			// Helper lambda to emit a face with vertex colors.
			//
			// For each exposed face we bake the same per-face aoID byte that GL's
			// `OptimizedVoxelModel.fs` uses, then store per-vertex (aoX, aoY) atlas
			// coords so the no-radiosity fragment shader can sample the 2D AO atlas
			// (Gfx/AmbientOcclusion.png). Each face vertex sits at one of the four
			// 16×16-tile corners; v[0,1,2,3] wind CCW around the quad so the corners
			// in AO space are (lo,lo)→(hi,lo)→(hi,hi)→(lo,hi).
			auto EmitFace = [&](int x, int y, int z, int nx, int ny, int nz, uint32_t color) {
				uint32_t idx = (uint32_t)vertices.size();

				// Extract RGB components
				uint8_t r = color & 0xFF;
				uint8_t g = (color >> 8) & 0xFF;
				uint8_t b = (color >> 16) & 0xFF;

				// Calculate face vertices based on normal direction
				Vertex v[4];
				for (int i = 0; i < 4; i++) {
					v[i].nx = nx;
					v[i].ny = ny;
					v[i].nz = nz;
					v[i].colorR = r;
					v[i].colorG = g;
					v[i].colorB = b;
					v[i].positionPadding = 0;
				}

				// Per-face geometry + AO sample axes (u along v[0]→v[1], v along v[0]→v[3]).
				int aoSampleX = x, aoSampleY = y, aoSampleZ = z;
				int ux = 0, uy = 0, uz = 0;
				int vx = 0, vy = 0, vz = 0;

				if (nx == 1) { // +X face
					v[0].x = x + 1; v[0].y = y;     v[0].z = z;
					v[1].x = x + 1; v[1].y = y + 1; v[1].z = z;
					v[2].x = x + 1; v[2].y = y + 1; v[2].z = z + 1;
					v[3].x = x + 1; v[3].y = y;     v[3].z = z + 1;
					aoSampleX = x + 1;
					uy = 1; vz = 1;
				} else if (nx == -1) { // -X face
					v[0].x = x; v[0].y = y;     v[0].z = z;
					v[1].x = x; v[1].y = y;     v[1].z = z + 1;
					v[2].x = x; v[2].y = y + 1; v[2].z = z + 1;
					v[3].x = x; v[3].y = y + 1; v[3].z = z;
					aoSampleX = x - 1;
					uz = 1; vy = 1;
				} else if (ny == 1) { // +Y face
					v[0].x = x;     v[0].y = y + 1; v[0].z = z;
					v[1].x = x;     v[1].y = y + 1; v[1].z = z + 1;
					v[2].x = x + 1; v[2].y = y + 1; v[2].z = z + 1;
					v[3].x = x + 1; v[3].y = y + 1; v[3].z = z;
					aoSampleY = y + 1;
					uz = 1; vx = 1;
				} else if (ny == -1) { // -Y face
					v[0].x = x;     v[0].y = y; v[0].z = z;
					v[1].x = x + 1; v[1].y = y; v[1].z = z;
					v[2].x = x + 1; v[2].y = y; v[2].z = z + 1;
					v[3].x = x;     v[3].y = y; v[3].z = z + 1;
					aoSampleY = y - 1;
					ux = 1; vz = 1;
				} else if (nz == 1) { // +Z face
					v[0].x = x;     v[0].y = y;     v[0].z = z + 1;
					v[1].x = x + 1; v[1].y = y;     v[1].z = z + 1;
					v[2].x = x + 1; v[2].y = y + 1; v[2].z = z + 1;
					v[3].x = x;     v[3].y = y + 1; v[3].z = z + 1;
					aoSampleZ = z + 1;
					ux = 1; vy = 1;
				} else { // -Z face (nz == -1)
					v[0].x = x;     v[0].y = y;     v[0].z = z;
					v[1].x = x;     v[1].y = y + 1; v[1].z = z;
					v[2].x = x + 1; v[2].y = y + 1; v[2].z = z;
					v[3].x = x + 1; v[3].y = y;     v[3].z = z;
					aoSampleZ = z - 1;
					uy = 1; vx = 1;
				}

				uint8_t aoID = calcAOID(m, aoSampleX, aoSampleY, aoSampleZ,
				                        ux, uy, uz, vx, vy, vz);
				uint8_t aoTexX = static_cast<uint8_t>((aoID & 15) * 16);
				uint8_t aoTexY = static_cast<uint8_t>((aoID >> 4) * 16);
				v[0].aoX = aoTexX;       v[0].aoY = aoTexY;
				v[1].aoX = aoTexX + 15;  v[1].aoY = aoTexY;
				v[2].aoX = aoTexX + 15;  v[2].aoY = aoTexY + 15;
				v[3].aoX = aoTexX;       v[3].aoY = aoTexY + 15;

				// Add vertices
				for (int i = 0; i < 4; i++) {
					vertices.push_back(v[i]);
				}

				// Add indices for two triangles
				indices.push_back(idx);
				indices.push_back(idx + 1);
				indices.push_back(idx + 2);
				indices.push_back(idx);
				indices.push_back(idx + 2);
				indices.push_back(idx + 3);
			};

			// Generate faces for all solid voxels
			for (int x = 0; x < w; x++) {
				for (int y = 0; y < h; y++) {
					for (int z = 0; z < d; z++) {
						if (!m->IsSolid(x, y, z))
							continue;

						uint32_t color = m->GetColor(x, y, z);

						// Check each face and emit if exposed
						if (!m->IsSolid(x + 1, y, z)) EmitFace(x, y, z, 1, 0, 0, color);
						if (!m->IsSolid(x - 1, y, z)) EmitFace(x, y, z, -1, 0, 0, color);
						if (!m->IsSolid(x, y + 1, z)) EmitFace(x, y, z, 0, 1, 0, color);
						if (!m->IsSolid(x, y - 1, z)) EmitFace(x, y, z, 0, -1, 0, color);
						if (!m->IsSolid(x, y, z + 1)) EmitFace(x, y, z, 0, 0, 1, color);
						if (!m->IsSolid(x, y, z - 1)) EmitFace(x, y, z, 0, 0, -1, color);
					}
				}
			}
		}

		void VulkanOptimizedVoxelModel::Prerender(VkCommandBuffer commandBuffer,
		                                          std::vector<client::ModelRenderParam> params,
		                                          bool ghostPass) {
			SPADES_MARK_FUNCTION();

			// Depth alone: the ghosts' before their colour (EQUAL), the rest's for the
			// depth pre-pass, which the lit pass then meets
			if (ghostPass)
				DrawInstances(commandBuffer, params, true, &PipelineCache::ghostDepthPipeline,
				              &PipelineCache::mirroredGhostDepthPipeline, PushedOpacity::Whole);
			else
				DrawInstances(commandBuffer, params, false, &PipelineCache::depthPipeline,
				              &PipelineCache::mirroredDepthPipeline, PushedOpacity::Opaque);
		}

		void VulkanOptimizedVoxelModel::RenderShadowMapPass(VkCommandBuffer commandBuffer,
		                                                    std::vector<client::ModelRenderParam> params,
		                                                    const Matrix4& lightMatrix,
		                                                    VkRenderPass shadowRenderPass) {
			SPADES_MARK_FUNCTION();

			if (numIndices == 0 || !vertexBuffer || !indexBuffer)
				return;

			if (params.empty())
				return;

			// Models can't share the map-chunk shadow pipeline (chunk vertex stride +
			// translation-only push constant). Build a dedicated one carrying the full
			// per-instance MVP, on first use: every shadow pass is compatible with it.
			if (sharedPipeline.shadowMapPipeline == VK_NULL_HANDLE)
				CreateShadowPipeline(renderer, shadowRenderPass);
			if (sharedPipeline.shadowMapPipeline == VK_NULL_HANDLE)
				return;

			vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
			                  sharedPipeline.shadowMapPipeline);

			// Bind vertex buffer
			VkBuffer vb = vertexBuffer->GetBuffer();
			VkDeviceSize offsets[] = {0};
			vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vb, offsets);

			// Bind index buffer
			vkCmdBindIndexBuffer(commandBuffer, indexBuffer->GetBuffer(), 0, VK_INDEX_TYPE_UINT32);

			// Render each shadow-casting instance with its own light-space MVP.
			// The sunlight path transforms local vertices as param.matrix * (pos +
			// origin) (see BasicModelVertexColor.vert), so bake the origin offset into
			// the matrix here rather than into the shader. mvp maps model-space ->
			// light clip space.
			Matrix4 originMatrix = Matrix4::Translate(origin);
			for (const auto& param : params) {
				if (param.depthHack || !param.castShadow || param.ghost)
					continue;
				Matrix4 mvp = lightMatrix * param.matrix * originMatrix;
				vkCmdPushConstants(commandBuffer, sharedPipeline.shadowMapPipelineLayout,
				                   VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(Matrix4), &mvp);
				vkCmdDrawIndexed(commandBuffer, numIndices, 1, 0, 0, 0);
			}
		}

		void VulkanOptimizedVoxelModel::PrepareSharedPipelines(VulkanRenderer& renderer) {
			SPADES_MARK_FUNCTION();

			if (sharedPipeline.pipeline == VK_NULL_HANDLE)
				CreatePipeline(renderer, renderer.GetOffscreenRenderPass());

			if ((int)renderer.GetSettings().r_modelShadows &&
			    sharedPipeline.shadowMapPipeline == VK_NULL_HANDLE)
				CreateShadowPipeline(renderer, renderer.GetShadowMapRenderer().GetRenderPass());
		}

		void VulkanOptimizedVoxelModel::CreateShadowPipeline(VulkanRenderer& renderer,
		                                                     VkRenderPass shadowRenderPass) {
			SPADES_MARK_FUNCTION();

			Handle<gui::SDLVulkanDevice> device = renderer.GetDevice();
			VkDevice vkDevice = device->GetDevice();

			// Tear down a stale pipeline/layout if the render pass changed.
			if (sharedPipeline.shadowMapPipeline != VK_NULL_HANDLE) {
				vkDeviceWaitIdle(vkDevice);
				vkDestroyPipeline(vkDevice, sharedPipeline.shadowMapPipeline, nullptr);
				sharedPipeline.shadowMapPipeline = VK_NULL_HANDLE;
			}
			if (sharedPipeline.shadowMapPipelineLayout != VK_NULL_HANDLE) {
				vkDestroyPipelineLayout(vkDevice, sharedPipeline.shadowMapPipelineLayout, nullptr);
				sharedPipeline.shadowMapPipelineLayout = VK_NULL_HANDLE;
			}

			// Depth-only vertex shader; reuse the empty map-chunk shadow fragment shader.
			VulkanShaderModule vertModule(vkDevice, "Shaders/Vulkan/ModelShadowMap.vert.spv");
			VulkanShaderModule fragModule(vkDevice, "Shaders/Vulkan/ShadowMap.frag.spv");

			// Pipeline layout: no descriptor sets, single mat4 push constant (the MVP).
			VkPushConstantRange pushRange{};
			pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
			pushRange.offset = 0;
			pushRange.size = sizeof(Matrix4);

			VkPipelineLayoutCreateInfo layoutInfo{};
			layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
			layoutInfo.setLayoutCount = 0;
			layoutInfo.pSetLayouts = nullptr;
			layoutInfo.pushConstantRangeCount = 1;
			layoutInfo.pPushConstantRanges = &pushRange;

			if (vkCreatePipelineLayout(vkDevice, &layoutInfo, nullptr,
			                           &sharedPipeline.shadowMapPipelineLayout) != VK_SUCCESS) {
				SPRaise("Failed to create model shadow pipeline layout");
			}

			VulkanGraphicsPipeline desc;
			desc.AddStage(VK_SHADER_STAGE_VERTEX_BIT, vertModule);
			desc.AddStage(VK_SHADER_STAGE_FRAGMENT_BIT, fragModule);

			// Vertex input: model format, position (uint8 x,y,z) at location 0 only.
			VkVertexInputBindingDescription binding{};
			binding.binding = 0;
			binding.stride = sizeof(Vertex);
			binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
			desc.vertexBindings = {binding};

			VkVertexInputAttributeDescription attr{};
			attr.binding = 0;
			attr.location = 0;
			attr.format = VK_FORMAT_R16G16B16A16_UINT;
			attr.offset = offsetof(Vertex, x);
			desc.vertexAttributes = {attr};

			// Models carry arbitrary (incl. negative-determinant) transforms, so cull
			// nothing: a depth-only caster must not drop faces based on winding.
			desc.rasterization.cullMode = VK_CULL_MODE_NONE;
			desc.rasterization.depthBiasEnable = VK_TRUE; // bias value set dynamically by the caller

			desc.depthStencil.depthTestEnable = VK_TRUE;
			desc.depthStencil.depthWriteEnable = VK_TRUE;
			desc.depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;

			// Depth-only pass: no colour attachments.
			desc.dynamicStates = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
			                      VK_DYNAMIC_STATE_DEPTH_BIAS};
			desc.layout = sharedPipeline.shadowMapPipelineLayout;
			desc.renderPass = shadowRenderPass;

			sharedPipeline.shadowMapPipeline =
			  desc.Create(vkDevice, renderer.GetPipelineCache(), "model shadow");
		}

		void VulkanOptimizedVoxelModel::RenderSunlightPass(VkCommandBuffer commandBuffer,
		                                                   std::vector<client::ModelRenderParam> params,
		                                                   bool ghostPass) {
			SPADES_MARK_FUNCTION();

			if (ghostPass)
				DrawInstances(commandBuffer, params, true, &PipelineCache::ghostColorPipeline,
				              &PipelineCache::mirroredGhostColorPipeline, PushedOpacity::Instance);
			else
				DrawInstances(commandBuffer, params, false, &PipelineCache::pipeline,
				              &PipelineCache::mirroredPipeline, PushedOpacity::Opaque);
		}

		void VulkanOptimizedVoxelModel::DrawInstances(
		  VkCommandBuffer commandBuffer, const std::vector<client::ModelRenderParam>& params,
		  bool ghostPass, VkPipeline PipelineCache::*pipelineMember,
		  VkPipeline PipelineCache::*mirroredPipelineMember, PushedOpacity pushedOpacity) {
			SPADES_MARK_FUNCTION();

			if (numIndices == 0 || !vertexBuffer || !indexBuffer)
				return;

			// Made on first use, shared by every model, valid for every scene pass:
			// those are all compatible, their formats and samples latched for the
			// renderer's life. Remade only with what their layout depends on
			// (`InvalidateSharedPipeline`).
			if (sharedPipeline.pipeline == VK_NULL_HANDLE)
				CreatePipeline(renderer, renderer.GetOffscreenRenderPass());

			const VkPipeline activePipeline = sharedPipeline.*pipelineMember;
			const VkPipeline activeMirroredPipeline = sharedPipeline.*mirroredPipelineMember;
			if (activePipeline == VK_NULL_HANDLE)
				return;

			// Bind pipeline (will be switched per-draw for mirrored models)
			VkPipeline boundPipeline = VK_NULL_HANDLE;
			auto bindPipeline = [&](VkPipeline p) {
				if (p != boundPipeline) {
					vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
					boundPipeline = p;
				}
			};
			bindPipeline(activePipeline);

			// The map's own light (set 0), neutral without a map, and the model
			// shadows' cascades (set 1)
			{
				const VkDescriptorSet mapSets[2] = {
				  renderer.GetMapLighting().GetDescriptorSet(),
				  renderer.GetShadowMapRenderer().GetSamplingDescriptorSet()};
				vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
				                        sharedPipeline.pipelineLayout, 0, 2, mapSets, 0, nullptr);
			}
			{
				// The frame's dynamic lights (set 2), lit in this pass
				VkDescriptorSet lightSet = renderer.GetSceneLights().GetDescriptorSet(
				  renderer.GetCurrentFrameIndex());
				vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
				                        sharedPipeline.pipelineLayout, 2, 1, &lightSet, 0, nullptr);
				// The view the pass sees the world through (set 3)
				renderer.BindSceneView(commandBuffer, sharedPipeline.pipelineLayout);
			}

			// Bind vertex buffer
			VkBuffer vb = vertexBuffer->GetBuffer();
			VkDeviceSize offsets[] = {0};
			vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vb, offsets);

			// Bind index buffer
			vkCmdBindIndexBuffer(commandBuffer, indexBuffer->GetBuffer(), 0, VK_INDEX_TYPE_UINT32);

			// The pass's view, the fog's colour included, is the scene view's; the fog
			// density is the model's own, from where it stands.
			const auto& eye = renderer.GetSceneDef().viewOrigin;
			float fogDist = renderer.GetFogDistance();

			bool mirror = renderer.IsRenderingMirror();
			int rw = renderer.GetRenderWidth();
			int rh = renderer.GetRenderHeight();

			// Draw each instance
			for (const auto& param : params) {
				if (mirror && param.depthHack)
					continue;
				if (ghostPass != param.ghost)
					continue;

				// Frustum cull
				{
					const auto& modelOrigin = param.matrix.GetOrigin();
					float rad = radius * param.matrix.GetAxis(0).GetLength();
					if (!renderer.SphereFrustrumCull(modelOrigin, rad))
						continue;
				}

				// Switch to mirrored pipeline when the effective winding is reversed.
				// A negative-determinant model matrix reverses winding; so does the
				// water reflection (mirror) pass, which scales the whole scene by
				// negative Z. XOR the two so culling stays correct when either — or
				// both — apply (matches GL toggling glFrontFace for the mirror pass).
				{
					const auto& ax = param.matrix.GetAxis(0);
					const auto& ay = param.matrix.GetAxis(1);
					const auto& az = param.matrix.GetAxis(2);
					bool isMirrored = Vector3::Dot(Vector3::Cross(ax, ay), az) < 0.0F;
					bindPipeline((isMirrored != mirror) ? activeMirroredPipeline : activePipeline);
				}


				// Compute fog density from model's world position
				Vector4 modelWorldPos4 = param.matrix * MakeVector4(origin.x, origin.y, origin.z, 1.0f);
				float dx = modelWorldPos4.x - eye.x;
				float dy = modelWorldPos4.y - eye.y;
				float horzDistSq = dx * dx + dy * dy;
				float fogDensity = std::min(horzDistSq / (fogDist * fogDist), 1.0f);

				ModelDrawConstants drawConstants{};
				drawConstants.modelMatrix = param.matrix;
				drawConstants.modelOrigin = origin;
				drawConstants.fogDensity = fogDensity;
				drawConstants.customColor = param.customColor;
				switch (pushedOpacity) {
					case PushedOpacity::Opaque: drawConstants.opacity = 0.0f; break;
					// The ghost depth prepass writes it whole (blend is off)
					case PushedOpacity::Whole: drawConstants.opacity = 1.0f; break;
					// A ghost's opacity, its alpha
					case PushedOpacity::Instance: drawConstants.opacity = param.opacity; break;
				}
				vkCmdPushConstants(commandBuffer, sharedPipeline.pipelineLayout,
				                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
				                   sizeof(drawConstants), &drawConstants);

				// Whether the model is outlined, for the lit pipelines to stamp; the
				// others' stencil reference is static or unused, and ignores it
				vkCmdSetStencilReference(commandBuffer, VK_STENCIL_FACE_FRONT_AND_BACK,
				                         param.drawOutline ? 0u : kStencilBitNoOutline);

				if (param.depthHack) {
					VkViewport vp{0.0f, (float)rh, (float)rw, -(float)rh, 0.0f, VulkanRenderer::kFirstPersonDepthEnd};
					vkCmdSetViewport(commandBuffer, 0, 1, &vp);
				}

				vkCmdDrawIndexed(commandBuffer, numIndices, 1, 0, 0, 0);

				if (param.depthHack) {
					VkViewport vp{0.0f, (float)rh, (float)rw, -(float)rh, 0.0f, 1.0f};
					vkCmdSetViewport(commandBuffer, 0, 1, &vp);
				}
			}
		}

		void VulkanOptimizedVoxelModel::RenderXRayPass(VkCommandBuffer commandBuffer,
		                                              std::vector<client::ModelRenderParam> params) {
			SPADES_MARK_FUNCTION();

			if (numIndices == 0 || !vertexBuffer || !indexBuffer)
				return;

			// The pass runs for every model type in the scene, but only a handful of
			// them are ever revealed, so leave before touching any state when none of
			// this type's instances asked for it.
			bool anyXRay = false;
			for (const auto& param : params) {
				if (param.xray) {
					anyXRay = true;
					break;
				}
			}
			if (!anyXRay)
				return;

			// The scene pass has already run by the time this is called, so the shared
			// pipeline exists; the x-ray variant is created alongside it.
			if (sharedPipeline.xrayPipeline == VK_NULL_HANDLE)
				return;

			VkPipeline boundPipeline = VK_NULL_HANDLE;
			auto bindPipeline = [&](VkPipeline p) {
				if (p != boundPipeline) {
					vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
					boundPipeline = p;
				}
			};
			bindPipeline(sharedPipeline.xrayPipeline);

			// Binding VK_NULL_HANDLE is undefined behaviour, so a mirrored variant that
			// failed to build degrades to the straight one: a negative-determinant
			// model is then culled the wrong way round, costing the reveal its near
			// faces, which beats an invalid command buffer.
			VkPipeline mirroredXRayPipeline = sharedPipeline.mirroredXRayPipeline != VK_NULL_HANDLE
			                                      ? sharedPipeline.mirroredXRayPipeline
			                                      : sharedPipeline.xrayPipeline;

			VkBuffer vb = vertexBuffer->GetBuffer();
			VkDeviceSize offsets[] = {0};
			vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vb, offsets);
			vkCmdBindIndexBuffer(commandBuffer, indexBuffer->GetBuffer(), 0, VK_INDEX_TYPE_UINT32);

			// The pass's view, the light's direction included, is the scene view's.
			renderer.BindSceneView(commandBuffer, sharedPipeline.xrayPipelineLayout);

			int rw = renderer.GetRenderWidth();
			int rh = renderer.GetRenderHeight();

			for (const auto& param : params) {
				if (!param.xray)
					continue;

				const auto& modelMatrix = param.matrix;
				const auto& ax = modelMatrix.GetAxis(0);
				const auto& ay = modelMatrix.GetAxis(1);
				const auto& az = modelMatrix.GetAxis(2);

				{
					float rad = radius * ax.GetLength();
					if (!renderer.SphereFrustrumCull(modelMatrix.GetOrigin(), rad))
						continue;
				}

				// This pass never runs in the mirror (a reflection of a revealed player
				// means nothing), so only the model's own winding can flip it.
				bool isMirrored = Vector3::Dot(Vector3::Cross(ax, ay), az) < 0.0F;
				bindPipeline(isMirrored ? mirroredXRayPipeline : sharedPipeline.xrayPipeline);

				ModelXRayDrawConstants drawConstants{};
				drawConstants.modelMatrix = modelMatrix;
				drawConstants.modelOrigin = origin;
				drawConstants.xrayColor = param.xrayColor;
				drawConstants.customColor = param.customColor;

				vkCmdPushConstants(commandBuffer, sharedPipeline.xrayPipelineLayout,
				                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
				                   0, sizeof(drawConstants), &drawConstants);

				if (param.depthHack) {
					VkViewport vp{0.0f, (float)rh, (float)rw, -(float)rh, 0.0f, VulkanRenderer::kFirstPersonDepthEnd};
					vkCmdSetViewport(commandBuffer, 0, 1, &vp);
				}

				vkCmdDrawIndexed(commandBuffer, numIndices, 1, 0, 0, 0);

				if (param.depthHack) {
					VkViewport vp{0.0f, (float)rh, (float)rw, -(float)rh, 0.0f, 1.0f};
					vkCmdSetViewport(commandBuffer, 0, 1, &vp);
				}
			}
		}

		void VulkanOptimizedVoxelModel::CreatePipeline(VulkanRenderer& renderer,
		                                               VkRenderPass renderPass) {
			SPADES_MARK_FUNCTION();

			Handle<gui::SDLVulkanDevice> device = renderer.GetDevice();
			VkDevice vkDevice = device->GetDevice();

			{
				sharedPipeline.physicalLighting = (int)renderer.GetSettings().r_physicalLighting != 0;
			}

			const bool physicalLighting = sharedPipeline.physicalLighting;
			VulkanShaderModule vertShaderModule(
			  vkDevice, physicalLighting ? "Shaders/Vulkan/BasicModelVertexColorPhys.vert.spv"
			                             : "Shaders/Vulkan/BasicModelVertexColor.vert.spv");
			VulkanShaderModule fragShaderModule(
			  vkDevice, physicalLighting ? "Shaders/Vulkan/BasicModelVertexColorPhys.frag.spv"
			                             : "Shaders/Vulkan/BasicModelVertexColor.frag.spv");

			// Specialization constant: USE_RADIOSITY (SceneLight/MapLight.glsl), for
			// the physical shader as for the basic one — picks the MapRadiosityNull
			// ambient when r_radiosity == 0, the radiosity one otherwise. Mirrors the
			// map renderer.
			int32_t useRadiosity = (int)renderer.GetSettings().r_radiosity != 0 ? 1 : 0;
			VkSpecializationMapEntry specEntry{};
			specEntry.constantID = 0;
			specEntry.offset = 0;
			specEntry.size = sizeof(int32_t);
			VkSpecializationInfo specInfo{};
			specInfo.mapEntryCount = 1;
			specInfo.pMapEntries = &specEntry;
			specInfo.dataSize = sizeof(int32_t);
			specInfo.pData = &useRadiosity;

			// Pipeline layout: what changes from draw to draw is pushed, in every
			// lighting mode alike.
			VkPushConstantRange pushConstantRange{};
			pushConstantRange.offset = 0;
			pushConstantRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
			pushConstantRange.size = sizeof(ModelDrawConstants);

			// Set 0 = the map's own light and set 1 = the model shadows' cascades,
			// the sets the map's lit pipeline binds; both outlive any map. The
			// Phys/ghost fragment shaders that don't declare set 1 are still
			// compatible with the wider layout. Set 2 = the frame's dynamic lights.
			// Set 3 = the pass's view.
			VkDescriptorSetLayout modelSetLayouts[4] = {
			    renderer.GetMapLighting().GetSetLayout(),
			    renderer.GetShadowMapRenderer().GetSamplingSetLayout(),
			    renderer.GetSceneLights().GetSetLayout(), renderer.GetSceneViewSetLayout()};

			VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
			pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
			pipelineLayoutInfo.setLayoutCount = 4;
			pipelineLayoutInfo.pSetLayouts = modelSetLayouts;
			pipelineLayoutInfo.pushConstantRangeCount = 1;
			pipelineLayoutInfo.pPushConstantRanges = &pushConstantRange;

			VkResult result = vkCreatePipelineLayout(vkDevice, &pipelineLayoutInfo, nullptr,
			                                         &sharedPipeline.pipelineLayout);
			if (result != VK_SUCCESS) {
				SPRaise("Failed to create pipeline layout (error code: %d)", result);
			}

			// What every pipeline of the scene pass shares: the vertex input, the
			// culling of back faces, and the pass and its sample count. Each one
			// below starts from a copy.
			VulkanGraphicsPipeline common;
			{
				VkVertexInputBindingDescription bindingDescription;
				std::array<VkVertexInputAttributeDescription, 5> attributeDescriptions;
				GetVertexInput(bindingDescription, attributeDescriptions);
				common.vertexBindings = {bindingDescription};
				common.vertexAttributes.assign(attributeDescriptions.begin(),
				                               attributeDescriptions.end());
			}
			common.rasterization.cullMode = VK_CULL_MODE_BACK_BIT;
			// Match the scene render pass sample count (MSAA). Models are
			// alpha-blended, so plain coverage (no alpha-to-coverage, which would
			// dither blended edges) is used.
			common.multisample.rasterizationSamples = device->GetSampleCount();
			common.renderPass = renderPass;

			VkPipelineCache pipelineCache = renderer.GetPipelineCache();

			// --- The lit pipelines ---
			{
				VulkanGraphicsPipeline desc = common;
				desc.AddStage(VK_SHADER_STAGE_VERTEX_BIT, vertShaderModule);
				desc.AddStage(VK_SHADER_STAGE_FRAGMENT_BIT, fragShaderModule, &specInfo);

				// Depth stencil. Clearing the world bit wherever a model lands in front
				// is the other half of the x-ray mark the map pipeline sets, and the
				// no-outline bit is the model's own, from the reference each draw
				// sets; see VulkanSceneStencil.h. The ghost depth pipeline below stamps
				// the no-outline bit alone; the ghost colour pipeline leaves the
				// stencil test off, and the x-ray's only tests it.
				desc.depthStencil.depthTestEnable = VK_TRUE;
				desc.depthStencil.depthWriteEnable = VK_TRUE;
				// Less or equal, as GL's sunlight pass: after a depth pre-pass the lit
				// pass meets the very depth its own vertex stage wrote there
				desc.depthStencil.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
				desc.depthStencil.stencilTestEnable = VK_TRUE;
				desc.depthStencil.front = MakeSurfaceStampStencilOp(0);
				desc.depthStencil.back = desc.depthStencil.front;

				desc.colorAttachments = {VulkanGraphicsPipeline::BlendedAttachment(
				  VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
				  VK_BLEND_FACTOR_ZERO)};

				// The stencil reference, which says whether the model is outlined,
				// changes from draw to draw (`DrawInstances`)
				desc.dynamicStates = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
				                      VK_DYNAMIC_STATE_STENCIL_REFERENCE};
				desc.layout = sharedPipeline.pipelineLayout;

				sharedPipeline.pipeline = desc.Create(vkDevice, pipelineCache, "model");

				// Mirrored variant: same pipeline, front-face culled (for models with negative-scale matrices)
				desc.rasterization.cullMode = VK_CULL_MODE_FRONT_BIT;
				sharedPipeline.mirroredPipeline =
				  desc.Create(vkDevice, pipelineCache, "mirrored model");
			}

			// --- The depth pre-pass's ---
			//
			// The same vertex stage (`invariant gl_Position`, so the depth matches
			// the lit pass's bit for bit) and a fragment stage clipping away just
			// what the lit one does, below the mirror's water plane. No colour, no
			// stencil: the lit pass stamps the surface bits.
			{
				VulkanShaderModule depthFragModule(vkDevice,
				                                   physicalLighting
				                                     ? "Shaders/Vulkan/ModelDepthPhys.frag.spv"
				                                     : "Shaders/Vulkan/ModelDepth.frag.spv");

				VulkanGraphicsPipeline desc = common;
				desc.AddStage(VK_SHADER_STAGE_VERTEX_BIT, vertShaderModule);
				desc.AddStage(VK_SHADER_STAGE_FRAGMENT_BIT, depthFragModule);

				desc.depthStencil.depthTestEnable = VK_TRUE;
				desc.depthStencil.depthWriteEnable = VK_TRUE;
				desc.depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;

				VkPipelineColorBlendAttachmentState noColor{};
				noColor.colorWriteMask = 0;
				desc.colorAttachments = {noColor};
				desc.layout = sharedPipeline.pipelineLayout;

				sharedPipeline.depthPipeline =
				  desc.Create(vkDevice, pipelineCache, "model depth pre-pass");

				desc.rasterization.cullMode = VK_CULL_MODE_FRONT_BIT;
				sharedPipeline.mirroredDepthPipeline =
				  desc.Create(vkDevice, pipelineCache, "mirrored model depth pre-pass");
			}

			SPLog("Created shared model rendering pipeline (vertex colors)");

			// (Outlines are produced by the screen-space cavity post-process
			// pass — see VulkanCavityOutlineFilter — so the model renderer no
			// longer owns an outline pipeline.)

			// --- Create ghost depth pipeline (depth prepass for transparent models) ---
			{
				// The lit pass's shaders, the fragment one unspecialized
				VulkanGraphicsPipeline desc = common;
				desc.AddStage(VK_SHADER_STAGE_VERTEX_BIT, vertShaderModule);
				desc.AddStage(VK_SHADER_STAGE_FRAGMENT_BIT, fragShaderModule);

				// Depth: write depth, compare LESS. A ghost draws no outline, as in
				// GL, so it stamps the no-outline bit where it lands in front.
				desc.depthStencil.depthTestEnable = VK_TRUE;
				desc.depthStencil.depthWriteEnable = VK_TRUE;
				desc.depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;
				desc.depthStencil.stencilTestEnable = VK_TRUE;
				desc.depthStencil.front = MakeGhostStampStencilOp();
				desc.depthStencil.back = desc.depthStencil.front;

				// Write color (matches GL ghost prepass which renders full color + depth)
				desc.colorAttachments = {VulkanGraphicsPipeline::OpaqueAttachment()};
				desc.layout = sharedPipeline.pipelineLayout;

				sharedPipeline.ghostDepthPipeline =
				  desc.Create(vkDevice, pipelineCache, "model ghost depth");

				// Mirrored ghost depth variant
				desc.rasterization.cullMode = VK_CULL_MODE_FRONT_BIT;
				sharedPipeline.mirroredGhostDepthPipeline =
				  desc.Create(vkDevice, pipelineCache, "mirrored model ghost depth");

				SPLog("Created shared model ghost depth pipeline");
			}

			// --- Create ghost color pipeline (semi-transparent with EQUAL depth test) ---
			{
				VulkanShaderModule gcFragModule(
				  vkDevice, physicalLighting
				              ? "Shaders/Vulkan/BasicModelVertexColorPhysGhost.frag.spv"
				              : "Shaders/Vulkan/BasicModelVertexColorGhost.frag.spv");

				VulkanGraphicsPipeline desc = common;
				desc.AddStage(VK_SHADER_STAGE_VERTEX_BIT, vertShaderModule);
				desc.AddStage(VK_SHADER_STAGE_FRAGMENT_BIT, gcFragModule);

				// Depth: test EQUAL, no depth write (reads depth written by ghost depth prepass)
				desc.depthStencil.depthTestEnable = VK_TRUE;
				desc.depthStencil.depthWriteEnable = VK_FALSE;
				desc.depthStencil.depthCompareOp = VK_COMPARE_OP_EQUAL;

				// Alpha blending: SRC_ALPHA / ONE_MINUS_SRC_ALPHA
				desc.colorAttachments = {VulkanGraphicsPipeline::BlendedAttachment(
				  VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
				  VK_BLEND_FACTOR_ZERO)};
				desc.layout = sharedPipeline.pipelineLayout;

				sharedPipeline.ghostColorPipeline =
				  desc.Create(vkDevice, pipelineCache, "model ghost color");

				// Mirrored ghost color variant
				desc.rasterization.cullMode = VK_CULL_MODE_FRONT_BIT;
				sharedPipeline.mirroredGhostColorPipeline =
				  desc.Create(vkDevice, pipelineCache, "mirrored model ghost color");

				SPLog("Created shared model ghost color pipeline");
			}

			// --- Create x-ray pipeline (reveals a model where the world hides it) ---
			//
			// `Greater` keeps exactly the fragments something else is already in front
			// of, and the stencil narrows that to the fragments the world itself hides,
			// so a player is not revealed through another player. Depth writes stay
			// off: this is a second look at models the scene has already drawn, and it
			// must not push the depth buffer around.
			{
				VulkanShaderModule xrVertModule(vkDevice, "Shaders/Vulkan/ModelXRay.vert.spv");
				VulkanShaderModule xrFragModule(vkDevice, "Shaders/Vulkan/ModelXRay.frag.spv");

				// Own layout: the x-ray shaders read no textures at all (the
				// albedo is a vertex attribute), and push their own block. Only
				// the pass's view is bound, as set 3 like the solid pass's.
				VkPushConstantRange xrPushRange{};
				xrPushRange.offset = 0;
				xrPushRange.size = sizeof(ModelXRayDrawConstants);
				xrPushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

				const VkDescriptorSetLayout emptySet = renderer.GetSceneLights().GetEmptySetLayout();
				const VkDescriptorSetLayout xrSetLayouts[4] = {emptySet, emptySet, emptySet,
				                                               renderer.GetSceneViewSetLayout()};

				VkPipelineLayoutCreateInfo xrLayoutInfo{};
				xrLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
				xrLayoutInfo.setLayoutCount = 4;
				xrLayoutInfo.pSetLayouts = xrSetLayouts;
				xrLayoutInfo.pushConstantRangeCount = 1;
				xrLayoutInfo.pPushConstantRanges = &xrPushRange;

				result = vkCreatePipelineLayout(vkDevice, &xrLayoutInfo, nullptr,
				                                &sharedPipeline.xrayPipelineLayout);
				if (result != VK_SUCCESS) {
					SPLog("Warning: Failed to create x-ray pipeline layout (error code: %d)", result);
				} else {
					VulkanGraphicsPipeline desc = common;
					desc.AddStage(VK_SHADER_STAGE_VERTEX_BIT, xrVertModule);
					desc.AddStage(VK_SHADER_STAGE_FRAGMENT_BIT, xrFragModule);

					desc.depthStencil.depthTestEnable = VK_TRUE;
					desc.depthStencil.depthWriteEnable = VK_FALSE;
					desc.depthStencil.depthCompareOp = VK_COMPARE_OP_GREATER;
					desc.depthStencil.stencilTestEnable = VK_TRUE;
					desc.depthStencil.front = MakeWorldTestStencilOp();
					desc.depthStencil.back = desc.depthStencil.front;

					desc.colorAttachments = {VulkanGraphicsPipeline::BlendedAttachment(
					  VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
					  VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE)};
					desc.layout = sharedPipeline.xrayPipelineLayout;

					sharedPipeline.xrayPipeline =
					  desc.Create(vkDevice, pipelineCache, "model x-ray");

					desc.rasterization.cullMode = VK_CULL_MODE_FRONT_BIT;
					sharedPipeline.mirroredXRayPipeline =
					  desc.Create(vkDevice, pipelineCache, "mirrored model x-ray");

					SPLog("Created shared model x-ray pipeline");
				}
			}
		}

	} // namespace draw
} // namespace spades
