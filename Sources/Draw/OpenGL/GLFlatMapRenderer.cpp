/*
 Copyright (c) 2013 yvt

 This file is part of OpenSpades.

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

#include <cstdint>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#include "GLFlatMapRenderer.h"
#include "GLImage.h"
#include "GLRenderer.h"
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

		GLFlatMapRenderer::GLFlatMapRenderer(GLRenderer& r, client::GameMap& m)
		    : renderer(r), map(m) {
			SPADES_MARK_FUNCTION();

			chunkRows = m.Height() >> ChunkBits;
			chunkCols = m.Width() >> ChunkBits;
			chunkInvalid.assign((size_t)chunkRows * chunkCols, false);
			hasDirtyChunks = false;

			Handle<Bitmap> bmp(GenerateBitmap(0, 0, m.Width(), m.Height()), false);
			image = renderer.CreateImage(*bmp).Cast<GLImage>();

			image->Bind(IGLDevice::Texture2D);
			IGLDevice& dev = renderer.GetGLDevice();
			dev.TexParamater(IGLDevice::Texture2D, IGLDevice::TextureMagFilter, IGLDevice::Nearest);
			dev.TexParamater(IGLDevice::Texture2D, IGLDevice::TextureMinFilter, IGLDevice::Nearest);
		}

		GLFlatMapRenderer::~GLFlatMapRenderer() {}

		Bitmap* GLFlatMapRenderer::GenerateBitmap(int mx, int my, int w, int h) {
			SPADES_MARK_FUNCTION();
			auto bmp = Handle<Bitmap>::New(w, h);
			uint32_t* const pixels = bmp->GetPixels();
			client::GameMap* const gameMap = map.GetPointerOrNull();

			// x is the outer loop so that the map is read along y, which is how its
			// columns are laid out in memory. The bitmap is small enough to be written
			// across rows without missing the cache.
			for (int x = 0; x < w; x++) {
				uint32_t* out = pixels + x;
				for (int y = 0; y < h; y++, out += w) {
					// Bit `z` of a column is set when the block at depth `z` is solid, so
					// the lowest set bit is the topmost solid block.
					const std::uint64_t column = gameMap->GetSolidMap(mx + x, my + y);
					if (column == 0)
						continue;
					*out = gameMap->GetColor(mx + x, my + y, LowestSetBit(column)) | 0xFF000000UL;
				}
			}
			return std::move(bmp).Unmanage();
		}

		void GLFlatMapRenderer::GameMapChanged(int x, int y, int z, client::GameMap& map) {
			if (this->map.GetPointerOrNull() != &map)
				return;

			SPAssert(x >= 0);
			SPAssert(x < map.Width());
			SPAssert(y >= 0);
			SPAssert(y < map.Height());
			SPAssert(z >= 0);
			SPAssert(z < map.Depth());

			int chunkX = x >> ChunkBits;
			int chunkY = y >> ChunkBits;
			int chunkId = chunkX + chunkY * chunkCols;
			SPAssert(chunkId >= 0);
			SPAssert(chunkId < chunkCols * chunkRows);

			chunkInvalid[chunkId] = true;
			hasDirtyChunks = true;
		}

		void GLFlatMapRenderer::UpdateChunks() {
			// nothing changed since the last flush, skip the scan entirely.
			if (!hasDirtyChunks)
				return;

			for (size_t i = 0; i < chunkInvalid.size(); i++) {
				if (!chunkInvalid[i])
					continue;

				int chunkX = ((int)i) % chunkCols;
				int chunkY = ((int)i) / chunkCols;

				Handle<Bitmap> bmp(GenerateBitmap(chunkX * ChunkSize,
					chunkY * ChunkSize, ChunkSize, ChunkSize), false);
				try {
					image->SubImage(bmp.GetPointerOrNull(), chunkX * ChunkSize, chunkY * ChunkSize);
				} catch (...) {
					throw;
				}
				chunkInvalid[i] = false;
			}

			hasDirtyChunks = false;
		}

		void GLFlatMapRenderer::Draw(const AABB2& dest, const AABB2& src) {
			SPADES_MARK_FUNCTION();

			UpdateChunks();

			renderer.DrawImage(*image, dest, src);
		}

		void GLFlatMapRenderer::Draw(const Vector2& destTopLeft, const Vector2& destTopRight,
		                             const Vector2& destBottomLeft, const AABB2& src) {
			SPADES_MARK_FUNCTION();

			UpdateChunks();

			renderer.DrawImage(*image, destTopLeft, destTopRight, destBottomLeft, src);
		}
	} // namespace draw
} // namespace spades