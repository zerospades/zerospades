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

#include <cstdint>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#include "FlatMapBitmap.h"
#include <Client/GameMap.h>
#include <Core/Bitmap.h>
#include <Core/Debug.h>

namespace spades {
	namespace draw {
		namespace {
			/** Index of the lowest set bit of `v`, which must not be zero. */
			inline int LowestSetBit(std::uint64_t v) {
#if defined(_MSC_VER)
				unsigned long index;
				if (_BitScanForward(&index, (unsigned long)v))
					return (int)index;
				_BitScanForward(&index, (unsigned long)(v >> 32));
				return (int)index + 32;
#else
				return __builtin_ctzll(v);
#endif
			}
		} // namespace

		Handle<Bitmap> GenerateFlatMapBitmap(const client::GameMap& map, int mx, int my, int w,
		                                     int h) {
			SPADES_MARK_FUNCTION();
			auto bmp = Handle<Bitmap>::New(w, h);
			std::uint32_t* const pixels = bmp->GetPixels();

			// x is the outer loop so that the map is read along y, which is how its
			// columns are laid out in memory. The bitmap is small enough to be written
			// across rows without missing the cache.
			for (int x = 0; x < w; x++) {
				std::uint32_t* out = pixels + x;
				for (int y = 0; y < h; y++, out += w) {
					// Bit `z` of a column is set when the block at depth `z` is solid, so
					// the lowest set bit is the topmost solid block.
					const std::uint64_t column = map.GetSolidMap(mx + x, my + y);
					*out = column == 0 ? 0
					                   : map.GetColor(mx + x, my + y, LowestSetBit(column)) |
					                       0xFF000000UL;
				}
			}
			return bmp;
		}
	} // namespace draw
} // namespace spades
