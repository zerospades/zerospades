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

#include <array>

#include <vulkan/vulkan.h>

#include <Core/RefCountedObject.h>
#include <Draw/Vulkan/VulkanMemoryAllocator.h>

namespace spades {
	namespace gui {
		class SDLVulkanDevice;
	}

	namespace draw {
		class VulkanRenderer;
		class VulkanImage;

		/**
		 * What the lit pipelines (the map's, the models', the lit sprites') read
		 * of the map's own light, as their set 0 (`SceneLight/MapLight.glsl`):
		 *
		 *   0  the heightmap shadow
		 *   1  the ambient shadow volume
		 *   2  the radiosity volume, flat
		 *   3..5  the radiosity volumes along X, Y and Z
		 *   6  the ambient occlusion atlas (`Textures/AmbientOcclusion.png`)
		 *
		 * The layout and the set live as long as the renderer, so that the
		 * pipelines made from them do not depend on a map being set. Without a
		 * map the set holds neutral textures: no map shadow, an open sky, no
		 * bounced light.
		 */
		class VulkanMapLighting {
		public:
			/** The map's textures, as its renderers made them */
			struct MapTextures {
				VulkanImage* mapShadow;
				VkImageView ambientShadow;
				VkSampler ambientShadowSampler;
				/** Flat, X, Y, Z */
				std::array<VkImageView, 4> radiosity;
				VkSampler radiositySampler;
			};

			explicit VulkanMapLighting(VulkanRenderer&);
			~VulkanMapLighting();

			VulkanMapLighting(const VulkanMapLighting&) = delete;
			void operator=(const VulkanMapLighting&) = delete;

			VkDescriptorSetLayout GetSetLayout() const { return setLayout; }
			VkDescriptorSet GetDescriptorSet() const { return descriptorSet; }

			/** Points the set at a map's textures. No frame may be in flight. */
			void SetMap(const MapTextures&);
			/** Points the set back at the neutral textures. No frame may be in flight. */
			void ClearMap();

		private:
			/** A single texel of a 3D image, cleared to one value */
			struct Volume {
				VkImage image = VK_NULL_HANDLE;
				VmaAllocation allocation = VK_NULL_HANDLE;
				VkImageView view = VK_NULL_HANDLE;
			};

			Handle<gui::SDLVulkanDevice> device;

			VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
			VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
			VkDescriptorSet descriptorSet = VK_NULL_HANDLE;

			/** White: a map shadow no point lies under */
			Handle<VulkanImage> noMapShadow;
			/** The atlas, or white (no occlusion) if it could not be loaded */
			Handle<VulkanImage> ambientOcclusionAtlas;
			/** (1, 1): wholly open to the sky */
			Volume openSky;
			/** The radiosity's encoding of no light */
			Volume noRadiosity;
			VkSampler volumeSampler = VK_NULL_HANDLE;

			void Destroy();
			Volume CreateVolume(VkFormat format);
			void ClearVolumes();
			void Write(const MapTextures&);
		};

	} // namespace draw
} // namespace spades
