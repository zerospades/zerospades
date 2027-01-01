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

#include <Core/RefCountedObject.h>

namespace spades {
	class Bitmap;
	namespace client {
		class GameMap;
	}

	namespace draw {
		/**
		 * The map seen from straight above, one pixel per column: the colour of the
		 * column's topmost solid block, opaque, or transparent black where the column
		 * has none. Covers the `w` by `h` columns from `mx`, `my` on, which must lie
		 * within the map. The renderers' flat maps (the minimap and the large map) are
		 * drawn from it.
		 */
		Handle<Bitmap> GenerateFlatMapBitmap(const client::GameMap&, int mx, int my, int w,
		                                     int h);
	} // namespace draw
} // namespace spades
