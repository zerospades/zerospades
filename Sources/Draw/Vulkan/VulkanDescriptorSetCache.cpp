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

#include "VulkanDescriptorSetCache.h"

#include <algorithm>

#include <Core/Debug.h>
#include <Core/Exception.h>

namespace spades {
	namespace draw {

		namespace {
			bool IsImageType(VkDescriptorType type) {
				switch (type) {
					case VK_DESCRIPTOR_TYPE_SAMPLER:
					case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
					case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
					case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
					case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT: return true;
					default: return false;
				}
			}
			bool IsBufferType(VkDescriptorType type) {
				switch (type) {
					case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
					case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
					case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
					case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC: return true;
					default: return false;
				}
			}
		} // namespace

		std::size_t VulkanDescriptorSetCache::KeyHash::operator()(const Key& key) const {
			std::uint64_t hash = 1469598103934665603ull;
			for (std::uint64_t word : key)
				hash = (hash ^ word) * 1099511628211ull;
			return static_cast<std::size_t>(hash);
		}

		VulkanDescriptorSetCache::VulkanDescriptorSetCache(
		  Handle<gui::SDLVulkanDevice> dev, VkDescriptorSetLayout layout,
		  std::vector<VkDescriptorPoolSize> sizesPerSet)
		    : ImageViewObserver(*dev),
		      device(std::move(dev)),
		      layout(layout),
		      sizesPerSet(std::move(sizesPerSet)) {}

		VulkanDescriptorSetCache::~VulkanDescriptorSetCache() {
			for (VkDescriptorPool pool : pools)
				vkDestroyDescriptorPool(device->GetDevice(), pool, nullptr);
		}

		void VulkanDescriptorSetCache::Clear() {
			std::lock_guard<std::mutex> lock(mutex);
			for (const auto& entry : sets)
				freeSets.push_back(entry.second.set);
			sets.clear();
		}

		void VulkanDescriptorSetCache::ImageViewDestroyed(VkImageView view) {
			std::lock_guard<std::mutex> lock(mutex);
			for (auto it = sets.begin(); it != sets.end();) {
				const std::vector<VkImageView>& views = it->second.views;
				if (std::find(views.begin(), views.end(), view) != views.end()) {
					freeSets.push_back(it->second.set);
					it = sets.erase(it);
				} else {
					++it;
				}
			}
		}

		VkDescriptorSet VulkanDescriptorSetCache::Allocate() {
			if (!freeSets.empty()) {
				const VkDescriptorSet set = freeSets.back();
				freeSets.pop_back();
				return set;
			}

			VkDevice vkDevice = device->GetDevice();
			if (setsLeftInPool == 0) {
				std::vector<VkDescriptorPoolSize> sizes = sizesPerSet;
				for (VkDescriptorPoolSize& size : sizes)
					size.descriptorCount *= kSetsPerPool;

				VkDescriptorPoolCreateInfo info{};
				info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
				info.maxSets = kSetsPerPool;
				info.poolSizeCount = static_cast<std::uint32_t>(sizes.size());
				info.pPoolSizes = sizes.data();

				VkDescriptorPool pool = VK_NULL_HANDLE;
				const VkResult result = vkCreateDescriptorPool(vkDevice, &info, nullptr, &pool);
				if (result != VK_SUCCESS)
					SPRaise("Failed to create a descriptor pool (error %d)", (int)result);
				pools.push_back(pool);
				setsLeftInPool = kSetsPerPool;
			}

			VkDescriptorSetAllocateInfo info{};
			info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
			info.descriptorPool = pools.back();
			info.descriptorSetCount = 1;
			info.pSetLayouts = &layout;

			VkDescriptorSet set = VK_NULL_HANDLE;
			const VkResult result = vkAllocateDescriptorSets(vkDevice, &info, &set);
			if (result != VK_SUCCESS)
				SPRaise("Failed to allocate a descriptor set (error %d)", (int)result);
			setsLeftInPool--;
			return set;
		}

		VkDescriptorSet VulkanDescriptorSetCache::Get(const VkWriteDescriptorSet* writes,
		                                              std::uint32_t writeCount) {
			SPADES_MARK_FUNCTION_DEBUG();

			Key key;
			key.reserve(writeCount * 6);
			std::vector<VkImageView> views;
			for (std::uint32_t i = 0; i < writeCount; i++) {
				const VkWriteDescriptorSet& write = writes[i];
				key.push_back(((std::uint64_t)write.dstBinding << 32) | write.dstArrayElement);
				key.push_back(((std::uint64_t)write.descriptorType << 32) | write.descriptorCount);
				for (std::uint32_t k = 0; k < write.descriptorCount; k++) {
					if (IsImageType(write.descriptorType)) {
						const VkDescriptorImageInfo& image = write.pImageInfo[k];
						key.push_back((std::uint64_t)image.sampler);
						key.push_back((std::uint64_t)image.imageView);
						key.push_back((std::uint64_t)image.imageLayout);
						if (image.imageView != VK_NULL_HANDLE)
							views.push_back(image.imageView);
					} else if (IsBufferType(write.descriptorType)) {
						const VkDescriptorBufferInfo& buffer = write.pBufferInfo[k];
						key.push_back((std::uint64_t)buffer.buffer);
						key.push_back((std::uint64_t)buffer.offset);
						key.push_back((std::uint64_t)buffer.range);
					} else {
						SPRaise("Descriptor type %d is not one the cache keeps", (int)write.descriptorType);
					}
				}
			}

			std::lock_guard<std::mutex> lock(mutex);
			auto it = sets.find(key);
			if (it != sets.end())
				return it->second.set;

			const VkDescriptorSet set = Allocate();
			std::vector<VkWriteDescriptorSet> filled(writes, writes + writeCount);
			for (VkWriteDescriptorSet& write : filled)
				write.dstSet = set;
			vkUpdateDescriptorSets(device->GetDevice(), writeCount, filled.data(), 0, nullptr);

			sets.emplace(std::move(key), Entry{set, std::move(views)});
			return set;
		}

		VkDescriptorSet VulkanDescriptorSetCache::Get(VkImageView view, VkSampler sampler,
		                                              VkImageLayout imageLayout) {
			const VkDescriptorImageInfo image{sampler, view, imageLayout};
			VkWriteDescriptorSet write{};
			write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			write.dstBinding = 0;
			write.descriptorCount = 1;
			write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			write.pImageInfo = &image;
			return Get(&write, 1);
		}

	} // namespace draw
} // namespace spades
