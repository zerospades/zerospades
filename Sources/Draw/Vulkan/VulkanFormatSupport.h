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

#include <vulkan/vulkan.h>

#include <Core/Debug.h>
#include <Core/Exception.h>

namespace spades {
	namespace draw {

		/** Whether an optimally tiled image of `format` has all of `features`. */
		inline bool FormatSupports(VkPhysicalDevice physicalDevice, VkFormat format,
		                           VkFormatFeatureFlags features) {
			VkFormatProperties props;
			vkGetPhysicalDeviceFormatProperties(physicalDevice, format, &props);
			return (props.optimalTilingFeatures & features) == features;
		}

		/**
		 * The depth-only format for a target the renderer draws into itself (the
		 * model shadows' cascades, the model previews' depth): 32-bit float where
		 * the device has it as an attachment, which Vulkan does not require, or
		 * else what it does have. `D16_UNORM` is always one.
		 */
		inline VkFormat ChooseDepthFormat(VkPhysicalDevice physicalDevice,
		                                  VkFormatFeatureFlags features) {
			static const VkFormat candidates[] = {VK_FORMAT_D32_SFLOAT,
			                                      VK_FORMAT_X8_D24_UNORM_PACK32,
			                                      VK_FORMAT_D16_UNORM};
			for (VkFormat format : candidates) {
				if (FormatSupports(physicalDevice, format, features)) {
					if (format != VK_FORMAT_D32_SFLOAT) {
						static bool reported = false;
						if (!reported) {
							reported = true;
							SPLog("D32_SFLOAT depth targets not supported, using format %d",
							      (int)format);
						}
					}
					return format;
				}
			}
			SPRaise("No depth format is supported by this device");
		}

	} // namespace draw
} // namespace spades
