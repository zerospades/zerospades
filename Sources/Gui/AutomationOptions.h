/*
 Copyright (c) 2026 Fran6nd, ZeroSpades developers.

 This file is part of ZeroSpades, a fork of OpenSpades.

 ZeroSpades is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 ZeroSpades is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with ZeroSpades.  If not, see <http://www.gnu.org/licenses/>.

 */

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace spades {
	namespace gui {
		/**
		 * Options for running the program unattended, to check what it draws
		 * without anyone at the keyboard: set from the command line, read where
		 * they apply.
		 */
		struct AutomationOptions {
			/** Seconds after start to take a screenshot (into Screenshots/) and
			 *  quit; negative for never (--screenshot-quit). */
			float screenshotQuitAfter = -1.0F;
			/** Reference images the model editor opened with --open shows at once,
			 *  each across an axis (0 = x, 1 = y, 2 = z) (--editor-reference). */
			std::vector<std::pair<int, std::string>> editorReferences;
			/** How far the model editor opened with --open sees its model from,
			 *  within what zooming reaches; negative for where it frames the
			 *  model itself (--editor-distance). */
			float editorDistance = -1.0F;
			/** Whether the model editor opened with --open saves an image of the
			 *  model as its Render tool does, once its view has run a second, on
			 *  `editorRenderBackground` (0x00BBGGRR) or with
			 *  `editorRenderTransparent` on none (--editor-render). Cleared by
			 *  the editor that makes the image. */
			bool editorRender = false;
			std::uint32_t editorRenderBackground = 0;
			bool editorRenderTransparent = false;
			/** Whether the editor also saves, as screenshots, the frame of its
			 *  view before the one that image is made ahead of, and that one:
			 *  alike but for the status line if making the image left the view
			 *  as it was (--editor-render-frames). */
			bool editorRenderFrames = false;
		};

		AutomationOptions& Automation();
	} // namespace gui
} // namespace spades
