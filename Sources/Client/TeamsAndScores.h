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

#include <vector>

namespace spades {
	namespace client {
		class NetPacketReader;
		class World;

		/**
		 * Applies one *Teams and Scores* packet, received or replayed from a demo, to
		 * `world`, which must have the extension set. A truncated or unknown sub packet
		 * is ignored.
		 */
		void ApplyTeamsAndScoresPacket(NetPacketReader&, World& world);

		/** A whole Teams packet, packet id included, for the teams `world` was given.
		 * Empty when it has no Teams packet to repeat. */
		std::vector<char> EncodeTeamsAndScoresTeams(World& world);

		/** A whole Scores packet, packet id included, with the target and every score
		 * of `world` not at `0`. Without a world it carries nothing, which is what Map
		 * Start leaves. */
		std::vector<char> EncodeTeamsAndScoresScores(World* world);
	} // namespace client
} // namespace spades
