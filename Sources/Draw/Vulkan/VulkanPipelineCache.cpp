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

#include "VulkanPipelineCache.h"
#include <Gui/SDLVulkanDevice.h>
#include <Core/Debug.h>
#include <Core/FileManager.h>
#include <Core/IStream.h>
#include <cstring>
#include <vector>

namespace spades {
	namespace draw {

		namespace {
			// The driver's blob is stored behind its length and a checksum, as the
			// header the driver defines says nothing of the payload: a file cut
			// short while being written would keep a valid one.
			struct CacheFileHeader {
				uint32_t magic;
				uint32_t size;
				uint64_t checksum;
			};
			const uint32_t kCacheFileMagic = 0x4350535a; // "ZSPC"

			uint64_t Checksum(const uint8_t* data, size_t size) {
				// FNV-1a
				uint64_t hash = 0xcbf29ce484222325ull;
				for (size_t i = 0; i < size; i++) {
					hash ^= data[i];
					hash *= 0x100000001b3ull;
				}
				return hash;
			}
		} // namespace

		VulkanPipelineCache::VulkanPipelineCache(Handle<gui::SDLVulkanDevice> device)
			: device(device),
			  pipelineCache(VK_NULL_HANDLE) {

			cachePath = "PipelineCache.bin";

			VkPipelineCacheCreateInfo createInfo = {};
			createInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;

			std::vector<uint8_t> cacheData;
			if (LoadFromDisk()) {
				try {
					auto stream = FileManager::OpenForReading(cachePath.c_str());
					size_t fileSize = static_cast<size_t>(stream->GetLength());

					CacheFileHeader fileHeader = {};
					bool intact = fileSize > sizeof(fileHeader) &&
					              stream->Read(&fileHeader, sizeof(fileHeader)) == sizeof(fileHeader) &&
					              fileHeader.magic == kCacheFileMagic &&
					              fileHeader.size == fileSize - sizeof(fileHeader);
					if (intact) {
						cacheData.resize(fileHeader.size);
						intact = stream->Read(cacheData.data(), cacheData.size()) == cacheData.size() &&
						         Checksum(cacheData.data(), cacheData.size()) == fileHeader.checksum;
					}

					if (intact && ValidateCacheHeader(cacheData)) {
						storedChecksum = fileHeader.checksum;
						createInfo.initialDataSize = cacheData.size();
						createInfo.pInitialData = cacheData.data();
						SPLog("Loading pipeline cache from disk (%zu bytes)", cacheData.size());
					} else {
						SPLog("Pipeline cache validation failed, starting fresh");
						cacheData.clear();
					}
				} catch (const std::exception& e) {
					SPLog("Failed to read pipeline cache: %s", e.what());
					cacheData.clear();
				}
			}

			VkResult result = vkCreatePipelineCache(device->GetDevice(), &createInfo, nullptr, &pipelineCache);
			if (result != VK_SUCCESS) {
				SPLog("Failed to create pipeline cache (error code: %d), continuing without cache", result);
				pipelineCache = VK_NULL_HANDLE;
			} else {
				SPLog("Pipeline cache created successfully");
			}
		}

		VulkanPipelineCache::~VulkanPipelineCache() {
			SaveToDisk();

			if (pipelineCache != VK_NULL_HANDLE) {
				vkDestroyPipelineCache(device->GetDevice(), pipelineCache, nullptr);
			}
		}

		bool VulkanPipelineCache::LoadFromDisk() {
			try {
				return FileManager::FileExists(cachePath.c_str());
			} catch (...) {
				return false;
			}
		}

		bool VulkanPipelineCache::ValidateCacheHeader(const std::vector<uint8_t>& data) {
			if (data.size() < sizeof(VkPipelineCacheHeaderVersionOne)) {
				return false;
			}

			const VkPipelineCacheHeaderVersionOne* header =
				reinterpret_cast<const VkPipelineCacheHeaderVersionOne*>(data.data());

			if (header->headerSize < sizeof(VkPipelineCacheHeaderVersionOne)) {
				return false;
			}

			if (header->headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE) {
				SPLog("Pipeline cache header version mismatch");
				return false;
			}

			VkPhysicalDeviceProperties props;
			vkGetPhysicalDeviceProperties(device->GetPhysicalDevice(), &props);

			if (header->vendorID != props.vendorID) {
				SPLog("Pipeline cache vendor ID mismatch");
				return false;
			}

			if (header->deviceID != props.deviceID) {
				SPLog("Pipeline cache device ID mismatch");
				return false;
			}

			if (memcmp(header->pipelineCacheUUID, props.pipelineCacheUUID, VK_UUID_SIZE) != 0) {
				SPLog("Pipeline cache UUID mismatch");
				return false;
			}

			return true;
		}

		void VulkanPipelineCache::SaveToDisk() {
			if (pipelineCache == VK_NULL_HANDLE) {
				return;
			}

			size_t cacheSize = 0;
			VkResult result = vkGetPipelineCacheData(device->GetDevice(), pipelineCache, &cacheSize, nullptr);
			if (result != VK_SUCCESS || cacheSize == 0) {
				SPLog("Failed to get pipeline cache size");
				return;
			}

			std::vector<uint8_t> cacheData(cacheSize);
			result = vkGetPipelineCacheData(device->GetDevice(), pipelineCache, &cacheSize, cacheData.data());
			if (result != VK_SUCCESS) {
				SPLog("Failed to get pipeline cache data");
				return;
			}

			// The driver may have returned less than it first announced
			cacheData.resize(cacheSize);

			CacheFileHeader fileHeader;
			fileHeader.magic = kCacheFileMagic;
			fileHeader.size = static_cast<uint32_t>(cacheData.size());
			fileHeader.checksum = Checksum(cacheData.data(), cacheData.size());
			if (fileHeader.checksum == storedChecksum)
				return;

			// Written beside the cache and renamed over it, so that a write cut
			// short leaves the previous cache in place
			const std::string tempPath = cachePath + ".tmp";
			try {
				{
					auto stream = FileManager::OpenForWriting(tempPath.c_str());
					stream->Write(&fileHeader, sizeof(fileHeader));
					stream->Write(cacheData.data(), cacheData.size());
				}
				if (!FileManager::RenameFile(tempPath.c_str(), cachePath.c_str())) {
					// Not every platform renames over an existing file
					FileManager::RemoveFile(cachePath.c_str());
					if (!FileManager::RenameFile(tempPath.c_str(), cachePath.c_str())) {
						FileManager::RemoveFile(tempPath.c_str());
						SPLog("Failed to move the pipeline cache into place");
						return;
					}
				}
				storedChecksum = fileHeader.checksum;
				SPLog("Pipeline cache saved to disk (%zu bytes)", cacheData.size());
			} catch (const std::exception& e) {
				SPLog("Failed to save pipeline cache: %s", e.what());
			}
		}

	} // namespace draw
} // namespace spades
