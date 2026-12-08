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

#include "VulkanFlatMapRenderer.h"
#include "VulkanRenderer.h"
#include "VulkanImage.h"
#include "VulkanImageWrapper.h"
#include <Gui/SDLVulkanDevice.h>
#include <Client/GameMap.h>
#include <Client/IImage.h>
#include <Core/Bitmap.h>
#include <Core/Debug.h>
#include <Draw/FlatMapBitmap.h>

namespace spades {
	namespace draw {
		VulkanFlatMapRenderer::VulkanFlatMapRenderer(VulkanRenderer& r, client::GameMap& m)
		    : renderer(r), map(m) {
			SPADES_MARK_FUNCTION();

			chunkRows = m.Height() >> ChunkBits;
			chunkCols = m.Width() >> ChunkBits;
			for (int i = 0; i < chunkRows * chunkCols; i++)
				chunkInvalid.push_back(false);
			hasDirtyChunks = false;

			Handle<Bitmap> bmp(GenerateBitmap(0, 0, m.Width(), m.Height()), false);
			image = renderer.CreateImage(*bmp);

			auto* wrapper = dynamic_cast<VulkanImageWrapper*>(image.GetPointerOrNull());
			if (wrapper && wrapper->GetVulkanImage()) {
				wrapper->GetVulkanImage()->CreateSampler(
					VK_FILTER_NEAREST, VK_FILTER_NEAREST,
					VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
			}
		}

		VulkanFlatMapRenderer::~VulkanFlatMapRenderer() {}

		Bitmap* VulkanFlatMapRenderer::GenerateBitmap(int mx, int my, int w, int h) {
			SPADES_MARK_FUNCTION();
			return GenerateFlatMapBitmap(*map, mx, my, w, h).Unmanage();
		}

		void VulkanFlatMapRenderer::GameMapChanged(int x, int y, int z, client::GameMap& map) {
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

		void VulkanFlatMapRenderer::UpdateChunks() {
			// Each dirty chunk costs a staging buffer, a one-shot command buffer and a
			// queue stall, so the common case -- nothing was dug or built this frame --
			// must not even scan the chunk list.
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
					image->Update(*bmp, chunkX * ChunkSize, chunkY * ChunkSize);
				} catch (...) {
					throw;
				}
				chunkInvalid[i] = false;
			}

			hasDirtyChunks = false;
		}

		void VulkanFlatMapRenderer::Draw(const AABB2& dest, const AABB2& src) {
			SPADES_MARK_FUNCTION();

			UpdateChunks();

			renderer.DrawImage(*image, dest, src);
		}

		void VulkanFlatMapRenderer::Draw(const Vector2& destTopLeft, const Vector2& destTopRight,
		                                 const Vector2& destBottomLeft, const AABB2& src) {
			SPADES_MARK_FUNCTION();

			UpdateChunks();

			renderer.DrawImage(*image, destTopLeft, destTopRight, destBottomLeft, src);
		}
	} // namespace draw
} // namespace spades
