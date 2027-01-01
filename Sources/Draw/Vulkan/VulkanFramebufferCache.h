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
		class VulkanImage;

		/**
		 * The framebuffers one renderer or filter draws into, each made the first
		 * time its render pass and attachments are asked for and kept until one
		 * of those attachments' views is destroyed: a framebuffer never changes,
		 * so every frame, and every frame in flight, shares it.
		 *
		 * The render passes given must last as long as the cache, which is why
		 * each owner of render passes has its own.
		 */
		class VulkanFramebufferCache final : gui::SDLVulkanDevice::ImageViewObserver {
			struct Key {
				VkRenderPass renderPass;
				std::vector<VkImageView> views;
				std::uint32_t width, height;
				bool operator==(const Key& o) const {
					return renderPass == o.renderPass && views == o.views && width == o.width &&
					       height == o.height;
				}
			};
			struct KeyHash {
				std::size_t operator()(const Key& key) const;
			};

			Handle<gui::SDLVulkanDevice> device;
			// An image may be released, and its views destroyed, from another
			// thread than the one drawing
			std::mutex mutex;
			std::unordered_map<Key, VkFramebuffer, KeyHash> framebuffers;

			void ImageViewDestroyed(VkImageView view) override;

		public:
			explicit VulkanFramebufferCache(Handle<gui::SDLVulkanDevice> device);
			~VulkanFramebufferCache();

			/** The framebuffer of `renderPass` on `views`, `width` by `height` */
			VkFramebuffer Get(VkRenderPass renderPass, const VkImageView* views,
			                  std::uint32_t viewCount, std::uint32_t width, std::uint32_t height);
			/** The framebuffer of `renderPass` on `target` alone, at its size */
			VkFramebuffer Get(VkRenderPass renderPass, VulkanImage& target);

			/** Destroys every framebuffer, none of which may be in flight */
			void Clear();
		};

	} // namespace draw
} // namespace spades
