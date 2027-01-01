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

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include <vulkan/vulkan.h>

#include <Core/RefCountedObject.h>
#include <Gui/SDLVulkanDevice.h>

namespace spades {
	namespace draw {
		class VulkanBuffer;
		class VulkanImage;

		/**
		 * Takes what the CPU has for buffers and images in the GPU's own memory,
		 * and copies it there in the frame's command buffer, ahead of everything
		 * the frame draws: nothing is submitted apart and nothing waited for.
		 *
		 * What is given is copied at once into staging memory, so the caller
		 * keeps nothing, and is recorded in the order given. The staging memory
		 * of a frame serves again once that frame is done with.
		 */
		class VulkanUploader : public RefCountedObject {
			// Staging memory, filled from its start
			struct Block {
				Handle<VulkanBuffer> buffer;
				void* mapped = nullptr;
				VkDeviceSize used = 0;
			};
			struct Staged {
				VkBuffer buffer;
				VkDeviceSize offset;
			};
			struct BufferUpload {
				Handle<VulkanBuffer> target;
				Staged source;
				VkDeviceSize targetOffset;
				VkDeviceSize size;
			};
			struct ImageUpload {
				Handle<VulkanImage> target;
				Staged source;
				VkRect2D region;
				std::uint32_t layer;
			};

			// What a block is made to hold, unless one upload needs more
			static constexpr VkDeviceSize kBlockSize = 1u << 20;
			// The unused staging memory kept for the uploads to come: past it, a
			// block is freed once done with, so that a level's worth of images
			// staged at once does not stay
			static constexpr VkDeviceSize kRetainedSize = 8u << 20;

			Handle<gui::SDLVulkanDevice> device;

			// Images and models may be made from another thread than the one
			// drawing
			std::mutex mutex;
			// Holding what is yet to be recorded, the last of them being filled
			std::vector<Block> filling;
			// What the frame last recorded in a slot names: the staging memory it
			// reads, and what it copies to, which whoever asked for the upload may
			// have let go of since
			struct InFlight {
				std::vector<Block> blocks;
				std::vector<Handle<VulkanBuffer>> buffers;
				std::vector<Handle<VulkanImage>> images;
			};
			std::vector<InFlight> inFlight;
			std::vector<Block> unused;
			std::vector<BufferUpload> bufferUploads;
			std::vector<ImageUpload> imageUploads;
			bool closed = false;

			Staged Stage(const void* data, VkDeviceSize size);

		protected:
			~VulkanUploader();

		public:
			VulkanUploader(Handle<gui::SDLVulkanDevice> device, std::size_t framesInFlight);

			/**
			 * `target` holds the `size` bytes of `data` from `targetOffset` on, as
			 * of the next frame recorded. It was made with
			 * `VK_BUFFER_USAGE_TRANSFER_DST_BIT`.
			 */
			void Upload(VulkanBuffer& target, const void* data, VkDeviceSize size,
			            VkDeviceSize targetOffset = 0);

			/**
			 * A buffer in the GPU's own memory that serves as `usage` and holds
			 * the `size` bytes of `data` as of the next frame recorded: geometry
			 * that is drawn many times and written once.
			 */
			Handle<VulkanBuffer> CreateBuffer(VkBufferUsageFlags usage, const void* data,
			                                  VkDeviceSize size);

			/**
			 * `region` of `target`'s first level, in its layer `layer`, holds
			 * `pixels` as of the next frame recorded: tightly packed rows of the
			 * image's format, `size` bytes in all. The image is left to be read by
			 * shaders. It was made with `VK_IMAGE_USAGE_TRANSFER_DST_BIT`.
			 */
			void Upload(VulkanImage& target, const VkRect2D& region, const void* pixels,
			            VkDeviceSize size, std::uint32_t layer = 0);
			/** The same for the whole of `target` */
			void Upload(VulkanImage& target, const void* pixels, VkDeviceSize size);

			/** The frame last recorded in `frameSlot` is done with */
			void BeginFrame(std::size_t frameSlot);

			/**
			 * Records what was given since the last time into `commandBuffer`,
			 * the one of the frame in `frameSlot`, outside of a render pass and
			 * ahead of what reads it.
			 */
			void Flush(VkCommandBuffer commandBuffer, std::size_t frameSlot);

			/**
			 * The renderer is ending, with the device idle: lets go of everything,
			 * and of whatever is given from now on, by what outlives the renderer.
			 */
			void Close();
		};

	} // namespace draw
} // namespace spades
