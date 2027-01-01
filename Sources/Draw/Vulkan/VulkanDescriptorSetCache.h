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

#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <vulkan/vulkan.h>

#include <Core/RefCountedObject.h>
#include <Gui/SDLVulkanDevice.h>

namespace spades {
	namespace draw {

		/**
		 * The descriptor sets of one layout, each made and written the first time
		 * its contents are asked for and kept until one of the image views it
		 * names is destroyed: a set that is never rewritten serves every frame,
		 * and every frame in flight.
		 *
		 * A set is told apart by what it holds: the views, samplers and layouts
		 * of its images, the handles, offsets and ranges of its buffers. What
		 * those hold may change from frame to frame; the set need not. The owner
		 * calls `Clear` when it destroys a buffer or a sampler it had sets of,
		 * which no notification covers.
		 */
		class VulkanDescriptorSetCache final : gui::SDLVulkanDevice::ImageViewObserver {
			// What a set holds, flattened: a set is found by comparing these
			using Key = std::vector<std::uint64_t>;
			struct KeyHash {
				std::size_t operator()(const Key& key) const;
			};
			struct Entry {
				VkDescriptorSet set;
				std::vector<VkImageView> views;
			};

			// The sets a pool is made for: pools are added as the sets run out
			static constexpr std::uint32_t kSetsPerPool = 32;

			Handle<gui::SDLVulkanDevice> device;
			VkDescriptorSetLayout layout;
			std::vector<VkDescriptorPoolSize> sizesPerSet;

			// An image may be released, and its views destroyed, from another
			// thread than the one drawing
			std::mutex mutex;
			std::vector<VkDescriptorPool> pools;
			std::uint32_t setsLeftInPool = 0;
			// Sets whose contents are gone, to be written again
			std::vector<VkDescriptorSet> freeSets;
			std::unordered_map<Key, Entry, KeyHash> sets;

			VkDescriptorSet Allocate();
			void ImageViewDestroyed(VkImageView view) override;

		public:
			/**
			 * @param layout the sets' layout, which outlasts the cache
			 * @param sizesPerSet the descriptors one set of that layout holds, by
			 *        type
			 */
			VulkanDescriptorSetCache(Handle<gui::SDLVulkanDevice> device,
			                         VkDescriptorSetLayout layout,
			                         std::vector<VkDescriptorPoolSize> sizesPerSet);
			~VulkanDescriptorSetCache();

			/**
			 * The set holding what `writes` describe, which are those that would
			 * fill it whole: every binding of the layout, `dstSet` left out.
			 */
			VkDescriptorSet Get(const VkWriteDescriptorSet* writes, std::uint32_t writeCount);

			/** A set of one combined image sampler, at binding 0 */
			VkDescriptorSet Get(VkImageView view, VkSampler sampler,
			                    VkImageLayout imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

			/** Forgets every set, none of which may be in flight */
			void Clear();
		};

	} // namespace draw
} // namespace spades
