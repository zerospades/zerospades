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

#include "VulkanUploader.h"

#include <algorithm>
#include <cstring>

#include "VulkanBuffer.h"
#include "VulkanImage.h"
#include <Core/Debug.h>
#include <Core/Exception.h>

namespace spades {
	namespace draw {

		namespace {
			// A copy into an image starts at a multiple of its texel's size, none
			// of which is above this
			constexpr VkDeviceSize kStagingAlignment = 16;

			// The stages that read what is uploaded: geometry, and images sampled
			// by either shader
			constexpr VkPipelineStageFlags kShaderStages =
			  VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		} // namespace

		VulkanUploader::VulkanUploader(Handle<gui::SDLVulkanDevice> dev, std::size_t framesInFlight)
		    : device(std::move(dev)), inFlight(framesInFlight) {}

		VulkanUploader::~VulkanUploader() {}

		void VulkanUploader::Close() {
			// Let go of outside the lock, as in BeginFrame
			std::vector<BufferUpload> buffers;
			std::vector<ImageUpload> images;
			std::vector<InFlight> frames(inFlight.size());
			{
				std::lock_guard<std::mutex> lock(mutex);
				closed = true;
				buffers.swap(bufferUploads);
				images.swap(imageUploads);
				frames.swap(inFlight);
				filling.clear();
				unused.clear();
			}
		}

		VulkanUploader::Staged VulkanUploader::Stage(const void* data, VkDeviceSize size) {
			if (filling.empty() || filling.back().used + size > filling.back().buffer->GetSize()) {
				// A block done with that is large enough, or a new one
				auto found = std::find_if(unused.begin(), unused.end(), [size](const Block& block) {
					return block.buffer->GetSize() >= size;
				});
				if (found != unused.end()) {
					filling.push_back(std::move(*found));
					unused.erase(found);
				} else {
					Block block;
					block.buffer = Handle<VulkanBuffer>::New(
					  device, std::max(size, kBlockSize), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
					  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
					block.mapped = block.buffer->Map();
					filling.push_back(std::move(block));
				}
			}

			Block& block = filling.back();
			const Staged staged{block.buffer->GetBuffer(), block.used};
			std::memcpy(static_cast<char*>(block.mapped) + block.used, data,
			            static_cast<std::size_t>(size));
			block.used = (block.used + size + kStagingAlignment - 1) & ~(kStagingAlignment - 1);
			return staged;
		}

		void VulkanUploader::Upload(VulkanBuffer& target, const void* data, VkDeviceSize size,
		                            VkDeviceSize targetOffset) {
			SPADES_MARK_FUNCTION_DEBUG();
			if (size == 0)
				return;
			if (targetOffset + size > target.GetSize())
				SPRaise("An upload of %llu bytes at %llu does not fit a buffer of %llu",
				        (unsigned long long)size, (unsigned long long)targetOffset,
				        (unsigned long long)target.GetSize());

			std::lock_guard<std::mutex> lock(mutex);
			if (closed)
				return;
			bufferUploads.push_back(
			  {Handle<VulkanBuffer>(&target), Stage(data, size), targetOffset, size});
		}

		Handle<VulkanBuffer> VulkanUploader::CreateBuffer(VkBufferUsageFlags usage, const void* data,
		                                                  VkDeviceSize size) {
			Handle<VulkanBuffer> buffer =
			  Handle<VulkanBuffer>::New(device, size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
			                            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
			Upload(*buffer, data, size);
			return buffer;
		}

		void VulkanUploader::Upload(VulkanImage& target, const VkRect2D& region, const void* pixels,
		                            VkDeviceSize size, std::uint32_t layer) {
			SPADES_MARK_FUNCTION_DEBUG();
			if (size == 0)
				return;

			std::lock_guard<std::mutex> lock(mutex);
			if (closed)
				return;
			imageUploads.push_back({Handle<VulkanImage>(&target), Stage(pixels, size), region, layer});
		}

		void VulkanUploader::Upload(VulkanImage& target, const void* pixels, VkDeviceSize size) {
			Upload(target, VkRect2D{{0, 0}, {target.GetWidth(), target.GetHeight()}}, pixels, size);
		}

		void VulkanUploader::BeginFrame(std::size_t frameSlot) {
			// Let go of outside the lock: the last reference to an image destroys
			// it, which tells whoever holds sets or framebuffers of it
			InFlight done;
			{
				std::lock_guard<std::mutex> lock(mutex);

				VkDeviceSize kept = 0;
				for (const Block& block : unused)
					kept += block.buffer->GetSize();
				for (Block& block : inFlight[frameSlot].blocks) {
					if (kept + block.buffer->GetSize() > kRetainedSize)
						continue;
					kept += block.buffer->GetSize();
					block.used = 0;
					unused.push_back(std::move(block));
				}
				done = std::move(inFlight[frameSlot]);
				inFlight[frameSlot] = InFlight();
			}
		}

		void VulkanUploader::Flush(VkCommandBuffer commandBuffer, std::size_t frameSlot) {
			SPADES_MARK_FUNCTION();

			std::lock_guard<std::mutex> lock(mutex);
			if (bufferUploads.empty() && imageUploads.empty())
				return;

			// The command buffer names what it copies to until the frame is done
			// with, whoever else still holds it
			InFlight& frame = inFlight[frameSlot];

			if (!bufferUploads.empty()) {
				for (BufferUpload& upload : bufferUploads) {
					const VkBufferCopy copy{upload.source.offset, upload.targetOffset, upload.size};
					vkCmdCopyBuffer(commandBuffer, upload.source.buffer, upload.target->GetBuffer(),
					                1, &copy);
					frame.buffers.push_back(std::move(upload.target));
				}

				// Read from as vertices, indices or uniforms by what follows
				VkMemoryBarrier barrier{};
				barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
				barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
				barrier.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT |
				                        VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT;
				vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
				                     VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | kShaderStages, 0, 1,
				                     &barrier, 0, nullptr, 0, nullptr);
				bufferUploads.clear();
			}

			// An image stays a copy's destination through the uploads to it that
			// follow one another
			VulkanImage* writing = nullptr;
			const auto finish = [&]() {
				if (writing)
					writing->TransitionLayout(commandBuffer, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
					                          VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
					                          VK_PIPELINE_STAGE_TRANSFER_BIT, kShaderStages);
				writing = nullptr;
			};
			for (const ImageUpload& upload : imageUploads) {
				VulkanImage& image = *upload.target;
				if (writing != &image) {
					finish();
					frame.images.push_back(upload.target);
					// Whatever it held goes on being read outside of the region
					// written, unless it held nothing yet
					const bool fresh = image.GetCurrentLayout() == VK_IMAGE_LAYOUT_UNDEFINED;
					image.TransitionLayout(commandBuffer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
					                       fresh ? 0 : VK_ACCESS_SHADER_READ_BIT,
					                       VK_ACCESS_TRANSFER_WRITE_BIT,
					                       fresh ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : kShaderStages,
					                       VK_PIPELINE_STAGE_TRANSFER_BIT);
					writing = &image;
				}

				VkBufferImageCopy copy{};
				copy.bufferOffset = upload.source.offset;
				copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
				copy.imageSubresource.mipLevel = 0;
				copy.imageSubresource.baseArrayLayer = upload.layer;
				copy.imageSubresource.layerCount = 1;
				copy.imageOffset = {upload.region.offset.x, upload.region.offset.y, 0};
				copy.imageExtent = {upload.region.extent.width, upload.region.extent.height, 1};
				vkCmdCopyBufferToImage(commandBuffer, upload.source.buffer, image.GetImage(),
				                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
			}
			finish();
			imageUploads.clear();

			// The frame reads its staging memory until it is done with
			for (Block& block : filling)
				frame.blocks.push_back(std::move(block));
			filling.clear();
		}

	} // namespace draw
} // namespace spades
