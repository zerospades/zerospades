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

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <tuple>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#include "GLMapOccupancy.h"
#include "GLRenderer.h"
#include <Client/GameMap.h>
#include <Core/Debug.h>

namespace spades {
	namespace draw {
		namespace {
			/**
			 * The most clearance a block records, which is also the clearance of every
			 * block with no solid block within `kMaxClearance - 1` of it.
			 */
			constexpr int kMaxClearance = 8;

			/** The edge of a region uploaded at once, in blocks. */
			constexpr int kRegionSize = 16;

			// Every region is whole, and its rows meet the default unpack alignment.
			static_assert(client::GameMap::DefaultWidth % kRegionSize == 0 &&
			                client::GameMap::DefaultHeight % kRegionSize == 0 &&
			                client::GameMap::DefaultDepth % kRegionSize == 0,
			              "the map must be made of whole regions");
			static_assert(kRegionSize % 4 == 0, "region rows must be 4-byte aligned");

			// A block's change reaches the blocks within `kMaxClearance - 1` of it, which
			// lie in at most two regions along each axis.
			static_assert(kMaxClearance - 1 < kRegionSize, "a change must reach at most two regions");

			/** The bottom layer of a column, which the solid ground below the map reaches
			 * in one step. */
			constexpr std::uint64_t kBottomLayer = 1ULL << (client::GameMap::DefaultDepth - 1);
			static_assert(client::GameMap::DefaultDepth == 64, "a column must be 64 blocks deep");

			/** The rows of the map computed and uploaded at once when the texture is made,
			 * few enough for the working memory to stay in the cache. */
			constexpr int kStripRows = 32;
			static_assert(client::GameMap::DefaultHeight % kStripRows == 0,
			              "the map must be made of whole strips");

			/** `v` brought into `[0, size)`, the map wrapping around horizontally. */
			int Wrap(int v, int size) { return ((v % size) + size) % size; }

			/**
			 * Turns the 8 by 8 matrix of bytes held in `w`, one row per word, around its
			 * diagonal: byte `j` of `w[i]` goes to byte `i` of `w[j]`.
			 */
			inline void TransposeBytes(std::uint64_t (&w)[8]) {
				for (int i = 0; i < 4; i++) {
					const std::uint64_t a = w[i], b = w[i + 4];
					w[i] = (a & 0xFFFFFFFFULL) | (b << 32);
					w[i + 4] = (a >> 32) | (b & 0xFFFFFFFF00000000ULL);
				}
				for (int i = 0; i < 8; i += 4) {
					for (int k = 0; k < 2; k++) {
						const std::uint64_t a = w[i + k], b = w[i + k + 2];
						w[i + k] = (a & 0xFFFF0000FFFFULL) | ((b & 0xFFFF0000FFFFULL) << 16);
						w[i + k + 2] = ((a >> 16) & 0xFFFF0000FFFFULL) | (b & 0xFFFF0000FFFF0000ULL);
					}
				}
				for (int i = 0; i < 8; i += 2) {
					const std::uint64_t a = w[i], b = w[i + 1];
					w[i] = (a & 0xFF00FF00FF00FFULL) | ((b & 0xFF00FF00FF00FFULL) << 8);
					w[i + 1] = ((a >> 8) & 0xFF00FF00FF00FFULL) | (b & 0xFF00FF00FF00FF00ULL);
				}
			}

			/** Turns the 8 by 8 matrix of bits held in `x` around its diagonal: bit `j` of
			 * byte `i` goes to bit `i` of byte `j`. */
			inline std::uint64_t TransposeBits(std::uint64_t x) {
				std::uint64_t t = (x ^ (x >> 7)) & 0xAA00AA00AA00AAULL;
				x ^= t ^ (t << 7);
				t = (x ^ (x >> 14)) & 0xCCCC0000CCCCULL;
				x ^= t ^ (t << 14);
				t = (x ^ (x >> 28)) & 0xF0F0F0F0ULL;
				x ^= t ^ (t << 28);
				return x;
			}

			/** `bytes[b]` has byte `i` set to bit `i` of `b`, 0 or 1. */
			struct BitsToBytesTable {
				std::uint64_t bytes[256];
				BitsToBytesTable() {
					for (int b = 0; b < 256; b++) {
						std::uint64_t v = 0;
						for (int i = 0; i < 8; i++)
							v |= (std::uint64_t)((b >> i) & 1) << (8 * i);
						bytes[b] = v;
					}
				}
			};
		} // namespace

		GLMapOccupancy::GLMapOccupancy(GLRenderer& renderer, const client::GameMap& map)
		    : device(renderer.GetGLDevice()),
		      map(map),
		      waterLayerOpen((int)renderer.GetSettings().r_water != 0) {
			SPADES_MARK_FUNCTION();

			const IntVector3 size = MakeIntVector3(map.Width(), map.Height(), map.Depth());
			isRegionDirty.resize((std::size_t)(size.x / kRegionSize) * (size.y / kRegionSize) *
			                     (size.z / kRegionSize));

			// One strip of rows at a time: its working memory stays in the cache, and
			// there is no copy of the whole texture to fill and then read back.
			std::vector<std::uint8_t> strip;

			texture = device.GenTexture();
			device.BindTexture(IGLDevice::Texture3D, texture);
			// One block per texel: nothing in between to filter, and no mipmaps.
			device.TexParamater(IGLDevice::Texture3D, IGLDevice::TextureMagFilter,
			                    IGLDevice::Nearest);
			device.TexParamater(IGLDevice::Texture3D, IGLDevice::TextureMinFilter,
			                    IGLDevice::Nearest);
			device.TexParamater(IGLDevice::Texture3D, IGLDevice::TextureWrapS, IGLDevice::Repeat);
			device.TexParamater(IGLDevice::Texture3D, IGLDevice::TextureWrapT, IGLDevice::Repeat);
			device.TexParamater(IGLDevice::Texture3D, IGLDevice::TextureWrapR,
			                    IGLDevice::ClampToEdge);
			// The storage is made without content, and filled strip by strip.
			device.TexImage3D(IGLDevice::Texture3D, 0, IGLDevice::Red, size.x, size.y, size.z, 0,
			                  IGLDevice::Red, IGLDevice::UnsignedByte, nullptr);
			for (int y = 0; y < size.y; y += kStripRows) {
				ComputeClearance(0, y, size.x, kStripRows, strip);
				device.TexSubImage3D(IGLDevice::Texture3D, 0, 0, y, 0, size.x, kStripRows, size.z,
				                     IGLDevice::Red, IGLDevice::UnsignedByte, strip.data());
			}
		}

		GLMapOccupancy::~GLMapOccupancy() { device.DeleteTexture(texture); }

		int GLMapOccupancy::RegionIndex(const IntVector3& region) const {
			const int regionsX = map.Width() / kRegionSize;
			const int regionsY = map.Height() / kRegionSize;
			return region.x + (region.y + region.z * regionsY) * regionsX;
		}

		void GLMapOccupancy::ComputeClearance(int x0, int y0, int width, int height,
		                                      std::vector<std::uint8_t>& texels) const {
			static_assert(kMaxClearance == 8, "the bit planes below are made for 8 steps");

			// The solid blocks are grown by one block in every direction at a time, a
			// whole column of 64 at once: a block's clearance is the number of steps
			// before they reach it. A block's clearance only depends on the blocks
			// within `kMaxClearance - 1` of it, so the columns that far around the box
			// are grown with it.
			const int margin = kMaxClearance - 1;
			const int gridWidth = width + 2 * margin;
			const int gridHeight = height + 2 * margin;
			const int depth = map.Depth();
			SPAssert(depth == 64);
			SPAssert(width % 8 == 0);

			// Every cell of both is written before it is read, so they are not cleared.
			grown.resize((std::size_t)gridWidth * gridHeight);
			next.resize(grown.size());

			for (int gy = 0; gy < gridHeight; gy++) {
				const int y = Wrap(y0 - margin + gy, map.Height());
				for (int gx = 0; gx < gridWidth; gx++) {
					const int x = Wrap(x0 - margin + gx, map.Width());
					std::uint64_t column = map.GetSolidMap(x, y);
					// With the water drawn, the bottom layer is water wherever the layer
					// above it is open, and solid only under a solid block: the light
					// must see it as it is drawn, or the part of a wall below the
					// water's surface is buried, and black.
					if (waterLayerOpen)
						column = (column & ~kBottomLayer) | ((column << 1) & kBottomLayer);
					grown[gx + (std::size_t)gy * gridWidth] = column;
				}
			}

			// A block's clearance is the first step that reached it, or 8 if none did. The
			// grown blocks only ever increase, so the clearance's bits come straight out
			// of a few of the steps, with `g<n>` the blocks reached within `n` steps:
			//   bit 0: g0 ^ g1 ^ g2 ^ g3 ^ g4 ^ g5 ^ g6 ^ g7
			//   bit 1: (g1 ^ g3) | (g5 ^ g7)
			//   bit 2: g3 ^ g7
			//   bit 3: ~g7
			// Each is one bit of a column per block, in four planes. Every plane is set
			// before it is read, so `reached` is not cleared either.
			const std::size_t layerSize = (std::size_t)width * height;
			reached.resize(layerSize * 4);
			std::uint64_t* const p0 = reached.data();
			std::uint64_t* const p1 = p0 + layerSize;
			std::uint64_t* const p2 = p1 + layerSize;
			std::uint64_t* const p3 = p2 + layerSize;

			for (int step = 0;; step++) {
				for (int y = 0; y < height; y++) {
					const std::uint64_t* const g =
					  grown.data() + margin + (std::size_t)(y + margin) * gridWidth;
					const std::size_t row = (std::size_t)y * width;
					std::uint64_t* const a0 = p0 + row;
					std::uint64_t* const a1 = p1 + row;
					std::uint64_t* const a2 = p2 + row;
					std::uint64_t* const a3 = p3 + row;
					switch (step) {
						case 0:
							for (int x = 0; x < width; x++)
								a0[x] = g[x];
							break;
						case 1:
							for (int x = 0; x < width; x++) {
								a0[x] ^= g[x];
								a1[x] = g[x];
							}
							break;
						case 3:
							for (int x = 0; x < width; x++) {
								a0[x] ^= g[x];
								a1[x] ^= g[x];
								a2[x] = g[x];
							}
							break;
						case 5:
							for (int x = 0; x < width; x++) {
								a0[x] ^= g[x];
								a3[x] = g[x];
							}
							break;
						case 7:
							for (int x = 0; x < width; x++) {
								a0[x] ^= g[x];
								a1[x] |= a3[x] ^ g[x];
								a2[x] ^= g[x];
								a3[x] = ~g[x];
							}
							break;
						default:
							for (int x = 0; x < width; x++)
								a0[x] ^= g[x];
							break;
					}
				}

				if (step == kMaxClearance - 1)
					break;

				// One more step: along x into `next`, then along y, and up and down a
				// block, back into `grown`. The grid's edge grows wrong, but no further in
				// than the steps taken, which stay within the margin. Below the map is
				// solid, as `GameMap` has it, so the bottom layer is reached from there.
				for (int gy = 0; gy < gridHeight; gy++) {
					const std::uint64_t* const in = grown.data() + (std::size_t)gy * gridWidth;
					std::uint64_t* const out = next.data() + (std::size_t)gy * gridWidth;
					for (int gx = 1; gx < gridWidth - 1; gx++)
						out[gx] = in[gx - 1] | in[gx] | in[gx + 1];
				}
				for (int gy = 1; gy < gridHeight - 1; gy++) {
					const std::uint64_t* const above = next.data() + (std::size_t)(gy - 1) * gridWidth;
					const std::uint64_t* const middle = above + gridWidth;
					const std::uint64_t* const below = middle + gridWidth;
					std::uint64_t* const out = grown.data() + (std::size_t)gy * gridWidth;
					for (int gx = 1; gx < gridWidth - 1; gx++) {
						const std::uint64_t column = above[gx] | middle[gx] | below[gx];
						out[gx] = column | (column << 1) | (column >> 1) | kBottomLayer;
					}
				}
			}

			// The texels are written a row of a layer at a time, in order. Blocks of 8 by
			// 8 are turned from bits along z to bytes along x first, so that 8 texels come
			// out of one table lookup per plane. The words of a row are kept apart, to
			// then write every layer's row whole: writing one block of 8 texels to each of
			// the 64 layers in turn would put them a power of two apart, which all fight
			// over the same few cache lines. The texels are stored as the machine does,
			// which is little endian.
			texels.resize(layerSize * depth);
			static const BitsToBytesTable table;
			const std::uint64_t* const expand = table.bytes;
			const int blocks = width / 8;
			const std::uint64_t* const planes[4] = {p0, p1, p2, p3};
			// Per group of 8 layers and plane, the words of every block of the row.
			std::vector<std::uint64_t> rowWords((std::size_t)8 * 4 * blocks);

			for (int y = 0; y < height; y++) {
				const std::size_t row = (std::size_t)y * width;
				for (int block = 0; block < blocks; block++) {
					for (int plane = 0; plane < 4; plane++) {
						std::uint64_t w[8];
						for (int i = 0; i < 8; i++)
							w[i] = planes[plane][row + block * 8 + i];
						TransposeBytes(w);
						for (int group = 0; group < 8; group++)
							rowWords[((std::size_t)group * 4 + plane) * blocks + block] =
							  TransposeBits(w[group]);
					}
				}

				for (int group = 0; group < 8; group++) {
					const std::uint64_t* const w0 = &rowWords[((std::size_t)group * 4) * blocks];
					const std::uint64_t* const w1 = w0 + blocks;
					const std::uint64_t* const w2 = w1 + blocks;
					const std::uint64_t* const w3 = w2 + blocks;
					for (int j = 0; j < 8; j++) {
						const int shift = 8 * j;
						std::uint8_t* const out =
						  texels.data() + (std::size_t)(group * 8 + j) * layerSize + row;
						for (int block = 0; block < blocks; block++) {
							const std::uint64_t v = expand[(w0[block] >> shift) & 0xFF] |
							                        (expand[(w1[block] >> shift) & 0xFF] << 1) |
							                        (expand[(w2[block] >> shift) & 0xFF] << 2) |
							                        (expand[(w3[block] >> shift) & 0xFF] << 3);
							std::memcpy(out + block * 8, &v, 8);
						}
					}
				}
			}
		}

		Vector3 GLMapOccupancy::GetSize() const {
			return MakeVector3((float)map.Width(), (float)map.Height(), (float)map.Depth());
		}

		void GLMapOccupancy::MarkRegionDirty(const IntVector3& region) {
			const int index = RegionIndex(region);
			if (isRegionDirty[index])
				return;
			isRegionDirty[index] = true;
			dirtyRegions.push_back(region);
		}

		void GLMapOccupancy::GameMapChanged(int x, int y, int z) {
			if (x < 0 || y < 0 || z < 0 || x >= map.Width() || y >= map.Height() ||
			    z >= map.Depth())
				return;

			// Every block whose clearance the change can alter
			const int reach = kMaxClearance - 1;
			const int xs[] = {Wrap(x - reach, map.Width()) / kRegionSize,
			                  Wrap(x + reach, map.Width()) / kRegionSize};
			const int ys[] = {Wrap(y - reach, map.Height()) / kRegionSize,
			                  Wrap(y + reach, map.Height()) / kRegionSize};
			const int zs[] = {std::max(z - reach, 0) / kRegionSize,
			                  std::min(z + reach, map.Depth() - 1) / kRegionSize};
			for (int rz : zs)
				for (int ry : ys)
					for (int rx : xs)
						MarkRegionDirty(MakeIntVector3(rx, ry, rz));
		}

		void GLMapOccupancy::Update() {
			if (dirtyRegions.empty())
				return;

			// The regions of a column of regions are grown together, at once.
			std::sort(dirtyRegions.begin(), dirtyRegions.end(),
			          [](const IntVector3& a, const IntVector3& b) {
				          return std::tie(a.y, a.x, a.z) < std::tie(b.y, b.x, b.z);
			          });

			const std::size_t layerSize = (std::size_t)kRegionSize * kRegionSize;

			device.BindTexture(IGLDevice::Texture3D, texture);
			for (std::size_t i = 0; i < dirtyRegions.size();) {
				const IntVector3 column = dirtyRegions[i];
				ComputeClearance(column.x * kRegionSize, column.y * kRegionSize, kRegionSize,
				                 kRegionSize, columnTexels);

				for (; i < dirtyRegions.size() && dirtyRegions[i].x == column.x &&
				       dirtyRegions[i].y == column.y;
				     i++) {
					const IntVector3 origin = dirtyRegions[i] * kRegionSize;
					device.TexSubImage3D(IGLDevice::Texture3D, 0, origin.x, origin.y, origin.z,
					                     kRegionSize, kRegionSize, kRegionSize, IGLDevice::Red,
					                     IGLDevice::UnsignedByte,
					                     columnTexels.data() + origin.z * layerSize);
					isRegionDirty[RegionIndex(dirtyRegions[i])] = false;
				}
			}
			dirtyRegions.clear();
		}
	} // namespace draw
} // namespace spades
