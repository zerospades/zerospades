/*
 Copyright (c) 2026 Francois ND
 based on code of OpenSpades (c) yvt 2013.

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
 along with ZeroSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

#pragma once

#include <cstdint>
#include <string>

#include <Core/CP437.h>
#include <Core/Strings.h>

namespace spades {
	namespace client {

		/** Walks the packet of a protocol extension, failing rather than reading past
		 * its end. `error` says what went wrong. */
		class ExtensionPacketReader {
			const std::string& data;
			size_t pos = 0;

		public:
			std::string error;

			explicit ExtensionPacketReader(const std::string& d) : data(d) {}

			bool AtEnd() const { return pos == data.size(); }

			bool Byte(std::uint8_t& out) {
				if (pos >= data.size()) {
					error = "a record runs past the end of the packet";
					return false;
				}
				out = static_cast<std::uint8_t>(data[pos++]);
				return true;
			}

			/** A NUL-terminated string, Code Page 437 or UTF-8 behind a `0xff`
			 * prefix, which comes out as UTF-8. `what` names it in an error. */
			bool String(std::string& out, const char* what) {
				auto end = data.find('\0', pos);
				if (end == std::string::npos) {
					error = Format("a {0} runs past the end of the packet", what);
					return false;
				}
				std::string raw = data.substr(pos, end - pos);
				pos = end + 1;
				// Control bytes are kept, as chat keeps them: CP437 decodes them to
				// its symbols, and in UTF-8 they are colour codes. Drawing makes
				// them safe; sending passes them on.
				if (!raw.empty() && static_cast<unsigned char>(raw[0]) == 0xFF) {
					out = raw.substr(1);
					if (!IsWellFormedUTF8(out)) {
						error = Format("a {0} is not well-formed UTF-8", what);
						return false;
					}
				} else {
					out = CP437::Decode(raw);
				}
				return true;
			}
		};
	} // namespace client
} // namespace spades
