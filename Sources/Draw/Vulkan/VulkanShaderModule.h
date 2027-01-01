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

#include <string>
#include <vector>

#include <vulkan/vulkan.h>

#include "VulkanSpirvCache.h"
#include <Core/Exception.h>

namespace spades {
	namespace draw {

		/**
		 * A shader module made from a compiled SPIR-V file of the resources
		 * (`Shaders/Vulkan/....spv`), destroyed with this object. A module is only
		 * needed while the pipelines made from it are being created, so this is a
		 * local of the function that creates them.
		 */
		class VulkanShaderModule {
			VkDevice device;
			VkShaderModule shaderModule = VK_NULL_HANDLE;

		public:
			VulkanShaderModule(VkDevice device, const std::string& path) : device(device) {
				const std::vector<uint32_t> code = SpirvCache::Load(path);

				VkShaderModuleCreateInfo info{};
				info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
				info.codeSize = code.size() * sizeof(uint32_t);
				info.pCode = code.data();
				const VkResult result = vkCreateShaderModule(device, &info, nullptr, &shaderModule);
				if (result != VK_SUCCESS)
					SPRaise("Failed to create the shader module of %s (error %d)", path.c_str(),
					        (int)result);
			}
			~VulkanShaderModule() { vkDestroyShaderModule(device, shaderModule, nullptr); }

			VulkanShaderModule(const VulkanShaderModule&) = delete;
			void operator=(const VulkanShaderModule&) = delete;

			operator VkShaderModule() const { return shaderModule; }
		};

	} // namespace draw
} // namespace spades
