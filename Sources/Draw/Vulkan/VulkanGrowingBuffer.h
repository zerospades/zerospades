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

#include <algorithm>
#include <cstring>

#include <vulkan/vulkan.h>

#include "VulkanBuffer.h"
#include <Core/RefCountedObject.h>
#include <Gui/SDLVulkanDevice.h>

namespace spades {
	namespace draw {

		/**
		 * A buffer the CPU fills anew each time it is used, kept from one use to
		 * the next and made again, twice as large as asked for, only when what it
		 * is given no longer fits.
		 *
		 * Whoever holds one holds one for each frame that may be in flight, and
		 * fills it only once that frame is done with: then the buffer it replaces
		 * when it grows is done with too.
		 */
		class VulkanGrowingBuffer {
			Handle<VulkanBuffer> buffer;
			void* mapped = nullptr;

		public:
			/**
			 * Holds `size` bytes of `data` from now on, and returns the buffer
			 * they are in.
			 * @param usage what the buffer serves as, the same at every call
			 * @param initialSize the least the buffer is made with
			 */
			VkBuffer Fill(const Handle<gui::SDLVulkanDevice>& device, VkBufferUsageFlags usage,
			              const void* data, VkDeviceSize size, VkDeviceSize initialSize) {
				if (!buffer || buffer->GetSize() < size) {
					const VkDeviceSize capacity =
					  std::max(initialSize, buffer ? std::max(size, buffer->GetSize() * 2) : size);
					buffer = Handle<VulkanBuffer>::New(device, capacity, usage,
					                                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
					                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
					mapped = buffer->Map();
				}
				std::memcpy(mapped, data, static_cast<std::size_t>(size));
				return buffer->GetBuffer();
			}

			/** Lets go of the buffer, which nothing in flight may use */
			void Reset() {
				buffer = Handle<VulkanBuffer>();
				mapped = nullptr;
			}
		};

	} // namespace draw
} // namespace spades
