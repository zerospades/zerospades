/*
 Copyright (c) 2014 Marco Schlumpp <marco.schlumpp@gmail.com>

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
#include <cstring>

#include "Bitmap.h"
#include "IBitmapCodec.h"
#include "IStream.h"

#include "pnglite.h"
#include <Core/Settings.h>

// zlib level for saved PNGs: 0 (no compression) to 9 (smallest). 6 is the zlib default.
DEFINE_SPADES_SETTING(core_pngCompressionLevel, "3");

namespace {
	unsigned WriteCallback(void* input, std::size_t size, std::size_t numel, void* user_ptr) {
		auto stream = static_cast<spades::IStream*>(user_ptr);
		stream->Write(input, size * numel);
		return static_cast<unsigned>(size * numel);
	}
} // namespace

namespace spades {
	class PngWriter : public IBitmapCodec {
	public:
		PngWriter() : IBitmapCodec() { png_init(nullptr, nullptr); }

		bool CanLoad() override { return false; }
		bool CanSave() override { return true; }

		bool CheckExtension(const std::string& filename) override {
			return EndsWith(filename, ".png");
		}

		std::string GetName() override {
			static std::string name("libpng exporter");
			return name;
		}

		Bitmap* Load(IStream* str) override {
			SPADES_MARK_FUNCTION();

			SPUnreachable();
		}

		void Save(IStream* stream, Bitmap* bmp) override {
			SPADES_MARK_FUNCTION();

			int err;

			png_t png_s;
			if ((err = png_open_write(&png_s, &WriteCallback, stream)))
				SPRaise("Error while png_open_write: %s", png_error_string(err));
			pnglite_set_compression_level(&png_s, core_pngCompressionLevel);

			const std::size_t width = bmp->GetWidth();
			const std::size_t height = bmp->GetHeight();
			const std::uint8_t* pixels = reinterpret_cast<const std::uint8_t*>(bmp->GetPixels());

			// Fully opaque images (screenshots) are stored as RGB: the alpha
			// channel would only add useless data to compress.
			bool opaque = true;
			for (std::size_t i = 0; i < width * height; ++i) {
				if (pixels[i * 4 + 3] != 255) {
					opaque = false;
					break;
				}
			}

			// Create flipped buffer, dropping the alpha channel if it is unused
			const std::size_t channels = opaque ? 3 : 4;
			const std::size_t dstRowBytes = width * channels;
			std::vector<std::uint8_t> buf(dstRowBytes * height);
			for (std::size_t y = 0; y < height; ++y) {
				const std::uint8_t* src = pixels + y * width * 4;
				std::uint8_t* dst = &buf[(height - 1 - y) * dstRowBytes];
				if (opaque) {
					for (std::size_t x = 0; x < width; ++x) {
						dst[x * 3 + 0] = src[x * 4 + 0];
						dst[x * 3 + 1] = src[x * 4 + 1];
						dst[x * 3 + 2] = src[x * 4 + 2];
					}
				} else {
					std::memcpy(dst, src, dstRowBytes);
				}
			}

			if ((err = png_set_data(&png_s, bmp->GetWidth(), bmp->GetHeight(), 8,
			                        opaque ? PNG_TRUECOLOR : PNG_TRUECOLOR_ALPHA, buf.data()))) {
				SPRaise("Error while png_set_data: %s", png_error_string(err));
			}
		}
	};

	static PngWriter sharedCodec;
} // namespace spades