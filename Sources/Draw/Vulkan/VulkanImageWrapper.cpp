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

#include "VulkanImageWrapper.h"
#include "VulkanImage.h"
#include "VulkanUploader.h"
#include <Gui/SDLVulkanDevice.h>
#include <Core/Bitmap.h>
#include <Core/Debug.h>

namespace spades {
	namespace draw {

		VulkanImageWrapper::VulkanImageWrapper(Handle<VulkanImage> img, Handle<VulkanUploader> up)
		    : image(std::move(img)),
		      uploader(std::move(up)),
		      width(static_cast<float>(image->GetWidth())),
		      height(static_cast<float>(image->GetHeight())) {
			SPADES_MARK_FUNCTION();
		}

		VulkanImageWrapper::~VulkanImageWrapper() {
			SPADES_MARK_FUNCTION();
		}

		Handle<VulkanImageWrapper> VulkanImageWrapper::Create(Handle<gui::SDLVulkanDevice> device,
		                                                      Handle<VulkanUploader> uploader,
		                                                      Bitmap& bitmap, VkFilter filter) {
			SPADES_MARK_FUNCTION();

			const uint32_t width = static_cast<uint32_t>(bitmap.GetWidth());
			const uint32_t height = static_cast<uint32_t>(bitmap.GetHeight());

			// The bitmap's bytes are red, green, blue and alpha in that order
			Handle<VulkanImage> image = Handle<VulkanImage>::New(
			  device, width, height, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL,
			  VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
			  VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
			image->CreateSampler(filter, filter, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
			uploader->Upload(*image, bitmap.GetPixels(), (VkDeviceSize)width * height * 4);

			return Handle<VulkanImageWrapper>::New(image, uploader);
		}

		void VulkanImageWrapper::Update(Bitmap& bmp, int x, int y) {
			SPADES_MARK_FUNCTION();

			// Rows in the bitmap's order, as the whole image was uploaded
			const uint32_t updateWidth = static_cast<uint32_t>(bmp.GetWidth());
			const uint32_t updateHeight = static_cast<uint32_t>(bmp.GetHeight());
			uploader->Upload(*image, VkRect2D{{x, y}, {updateWidth, updateHeight}}, bmp.GetPixels(),
			                 (VkDeviceSize)updateWidth * updateHeight * 4);
		}

	} // namespace draw
} // namespace spades
