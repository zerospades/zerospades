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

#include "VulkanFramebufferCache.h"

#include <algorithm>

#include "VulkanImage.h"
#include <Core/Debug.h>
#include <Core/Exception.h>

namespace spades {
	namespace draw {

		std::size_t VulkanFramebufferCache::KeyHash::operator()(const Key& key) const {
			std::size_t hash = std::hash<std::uint64_t>()((std::uint64_t)key.renderPass);
			for (VkImageView view : key.views)
				hash = hash * 1099511628211ull ^ std::hash<std::uint64_t>()((std::uint64_t)view);
			return hash * 1099511628211ull ^ (((std::size_t)key.width << 16) + key.height);
		}

		VulkanFramebufferCache::VulkanFramebufferCache(Handle<gui::SDLVulkanDevice> dev)
		    : ImageViewObserver(*dev), device(std::move(dev)) {}

		VulkanFramebufferCache::~VulkanFramebufferCache() { Clear(); }

		void VulkanFramebufferCache::Clear() {
			std::lock_guard<std::mutex> lock(mutex);
			for (const auto& entry : framebuffers)
				vkDestroyFramebuffer(device->GetDevice(), entry.second, nullptr);
			framebuffers.clear();
		}

		void VulkanFramebufferCache::ImageViewDestroyed(VkImageView view) {
			std::lock_guard<std::mutex> lock(mutex);
			for (auto it = framebuffers.begin(); it != framebuffers.end();) {
				const std::vector<VkImageView>& views = it->first.views;
				if (std::find(views.begin(), views.end(), view) != views.end()) {
					vkDestroyFramebuffer(device->GetDevice(), it->second, nullptr);
					it = framebuffers.erase(it);
				} else {
					++it;
				}
			}
		}

		VkFramebuffer VulkanFramebufferCache::Get(VkRenderPass renderPass, const VkImageView* views,
		                                          std::uint32_t viewCount, std::uint32_t width,
		                                          std::uint32_t height) {
			SPADES_MARK_FUNCTION_DEBUG();

			Key key{renderPass, std::vector<VkImageView>(views, views + viewCount), width, height};

			std::lock_guard<std::mutex> lock(mutex);
			auto it = framebuffers.find(key);
			if (it != framebuffers.end())
				return it->second;

			VkFramebufferCreateInfo info{};
			info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
			info.renderPass = renderPass;
			info.attachmentCount = viewCount;
			info.pAttachments = views;
			info.width = width;
			info.height = height;
			info.layers = 1;

			VkFramebuffer framebuffer = VK_NULL_HANDLE;
			const VkResult result =
			  vkCreateFramebuffer(device->GetDevice(), &info, nullptr, &framebuffer);
			if (result != VK_SUCCESS)
				SPRaise("Failed to create a framebuffer (error %d)", (int)result);
			framebuffers.emplace(std::move(key), framebuffer);
			return framebuffer;
		}

		VkFramebuffer VulkanFramebufferCache::Get(VkRenderPass renderPass, VulkanImage& target) {
			const VkImageView view = target.GetImageView();
			return Get(renderPass, &view, 1, static_cast<std::uint32_t>(target.GetWidth()),
			           static_cast<std::uint32_t>(target.GetHeight()));
		}

	} // namespace draw
} // namespace spades
