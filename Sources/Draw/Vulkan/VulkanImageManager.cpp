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

#include "VulkanImageManager.h"
#include "VulkanRenderer.h"
#include "VulkanImage.h"
#include "VulkanImageWrapper.h"
#include "VulkanUploader.h"
#include <Gui/SDLVulkanDevice.h>
#include <Core/Bitmap.h>
#include <Core/Debug.h>
#include <Core/Exception.h>

namespace spades {
	namespace draw {

		VulkanImageManager::VulkanImageManager(Handle<gui::SDLVulkanDevice> dev,
		                                       Handle<VulkanUploader> up)
		    : device(std::move(dev)), uploader(std::move(up)), whiteImage(nullptr) {
			SPADES_MARK_FUNCTION();
		}

		VulkanImageManager::~VulkanImageManager() {
			SPADES_MARK_FUNCTION();
			ClearCache();
		}

		Handle<client::IImage> VulkanImageManager::RegisterImage(const std::string& name) {
			SPADES_MARK_FUNCTION();

			// The default white image is built in memory. The legacy file name is
			// kept as an alias so existing callers and mods keep working.
			if (name == "*white" || name == "Gfx/White.tga")
				return GetWhiteImage();

			auto it = images.find(name);
			if (it == images.end()) {
				Handle<client::IImage> img = CreateImage(name);
				if (img) {
					images[name] = img;
				}
				return img;
			}
			return it->second;
		}

		Handle<client::IImage> VulkanImageManager::GetWhiteImage() {
			if (!whiteImage) {
				// Build the 1x1 white default image in memory.
				Handle<Bitmap> bmp = Handle<Bitmap>::New(1, 1);
				bmp->SetPixel(0, 0, 0xFFFFFFFF);
				whiteImage = CreateImage(*bmp, "*white");
			}
			return whiteImage;
		}

		Handle<client::IImage> VulkanImageManager::CreateImage(const std::string& name) {
			SPADES_MARK_FUNCTION();

			Handle<Bitmap> bmp;
			try {
				bmp = Bitmap::Load(name);
			} catch (const std::exception& ex) {
				SPLog("Failed to create Vulkan image '%s': %s", name.c_str(), ex.what());
				return Handle<client::IImage>();
			}
			if (!bmp) {
				SPLog("VulkanImageManager: Failed to load bitmap '%s'", name.c_str());
				return Handle<client::IImage>();
			}
			return CreateImage(*bmp, name);
		}

		Handle<client::IImage> VulkanImageManager::CreateImage(Bitmap& bmp,
		                                                       const std::string& name) {
			SPADES_MARK_FUNCTION();

			try {
				return VulkanImageWrapper::Create(device, uploader, bmp, VK_FILTER_LINEAR)
				  .Cast<client::IImage>();
			} catch (const std::exception& ex) {
				SPLog("Failed to create Vulkan image '%s': %s", name.c_str(), ex.what());
				return Handle<client::IImage>();
			}
		}

		void VulkanImageManager::ClearCache() {
			SPADES_MARK_FUNCTION();
			images.clear();
			whiteImage = Handle<client::IImage>();
		}

	} // namespace draw
} // namespace spades
