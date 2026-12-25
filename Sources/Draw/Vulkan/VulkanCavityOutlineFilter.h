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

#pragma once

#include <cstdint>
#include <vector>
#include <vulkan/vulkan.h>
#include "VulkanFramesInFlight.h"
#include <Core/RefCountedObject.h>

namespace spades {
	namespace gui {
		class SDLVulkanDevice;
	}
	namespace draw {
		class VulkanRenderer;
		class VulkanImage;

		// The scene's outlines, from its depth.
		//
		// One fullscreen draw that finds the edges by sampling the depth at
		// the centre and its four neighbours: where the Laplacian of the
		// linear depth is large next to the nearest of them, the scene is
		// darkened towards black, fading into the haze with the fog
		// distance. An edge belongs to the surface on its near side, and is
		// left out where that surface draws no outline (kStencilBitNoOutline,
		// VulkanSceneStencil.h), as GL leaves out such a model's, or lies at
		// or below the water's surface.
		//
		// It is drawn as GL draws its outlines, with the opaque scene: right
		// after it, before the water and every sprite, so that none of those
		// is outlined or crossed by an outline. It blends black over the
		// scene's colour in a colour-only pass of the scene
		// (VulkanFramebufferManager::GetSpriteRenderPass), reading the depth
		// and stencil copied or resolved for sampling once the opaque scene
		// is drawn.
		//
		// Why from the depth rather than GL's lines: wide lines are
		// unsupported on MoltenVK and Metal's line rasterisation flickers at
		// silhouettes; an inverted hull leaves seams at every voxel corner;
		// geometry shaders are unsupported on MoltenVK.
		//
		// Descriptor bindings (set 0):
		//   0 — depth   (combined sampler, SHADER_READ_ONLY, the resolved R32F depth)
		//   1 — stencil (combined sampler, SHADER_READ_ONLY, the resolved R8_UINT stencil)
		//   2 — waves   (combined sampler, SHADER_READ_ONLY, VulkanWaterRenderer's wave
		//                array, or a placeholder never read without waves)
		class VulkanCavityOutlineFilter {
			VulkanRenderer& renderer;
			Handle<gui::SDLVulkanDevice> device;

			static constexpr uint32_t kNumBindings = 3;
			/** Bound for the waves where there are none: two layers, to be an array */
			Handle<VulkanImage> noWaves;
			bool noWavesReady = false;
			VkDescriptorSetLayout texturesDSL = VK_NULL_HANDLE;

			VkPipelineLayout cavityLayout = VK_NULL_HANDLE;
			VkPipeline       cavityPipeline = VK_NULL_HANDLE;

			static constexpr int MAX_FRAME_SLOTS = MaxFramesInFlight;
			VkDescriptorPool perFrameDescPool[MAX_FRAME_SLOTS];

			void InitDescriptorSetLayout();
			void InitPipeline();
			void InitDescriptorPools();

			VkShaderModule LoadSPIRV(const char* path);

		public:
			VulkanCavityOutlineFilter(VulkanRenderer& renderer);
			~VulkanCavityOutlineFilter();

			VulkanCavityOutlineFilter(const VulkanCavityOutlineFilter&) = delete;
			VulkanCavityOutlineFilter& operator=(const VulkanCavityOutlineFilter&) = delete;

			/** Readies what the outlines read; outside a render pass, before Draw */
			void Prepare(VkCommandBuffer cmd);
			/** Draws the outlines in the scene's colour-only pass, begun. The water
			 * cut follows the waves of `waves` (r_water 2 or 3), if any. */
			void Draw(VkCommandBuffer cmd, VulkanImage* waves, int waveLevel);
		};

	} // namespace draw
} // namespace spades
