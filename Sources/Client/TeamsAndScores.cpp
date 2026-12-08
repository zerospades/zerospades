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

#include "TeamsAndScores.h"

#include <cstdint>
#include <string>

#include <Core/Debug.h>

#include "NetProtocol.h"
#include "World.h"

namespace spades {
	namespace client {
		namespace {
			constexpr int kMaxTeamEntries = 254;

			// A name has no length limit on the wire; this is the room it is given.
			constexpr std::size_t kMaxTeamNameBytes = 32;

			void WriteInt(std::vector<char>& data, uint32_t value) {
				data.push_back(static_cast<char>(value & 0xff));
				data.push_back(static_cast<char>((value >> 8) & 0xff));
				data.push_back(static_cast<char>((value >> 16) & 0xff));
				data.push_back(static_cast<char>((value >> 24) & 0xff));
			}

			void WriteScore(std::vector<char>& data, int id, int score) {
				data.push_back(static_cast<char>(id));
				WriteInt(data, static_cast<uint32_t>(score));
			}

			void ApplyTeams(NetPacketReader& r, World& world) {
				if (!HasSubPacketBytes(r, 2, "Teams and Scores"))
					return;

				const int listed = r.ReadByte();
				const int unlisted = r.ReadByte();

				// `SOLO` still describes its one team.
				const int numEntries = std::max(listed, 1) + unlisted;
				if (numEntries > kMaxTeamEntries) {
					SPLog("Ignoring a Teams packet with %d teams", numEntries);
					return;
				}

				// Read whole before any of it is applied: a packet cut short would
				// otherwise leave the teams half replaced.
				std::vector<World::Team> entries;
				for (int i = 0; i < numEntries; i++) {
					std::size_t nameLen = 0;
					while (3 + nameLen < r.GetNumRemainingBytes() && r.Peek(3 + nameLen) != 0)
						nameLen++;
					if (3 + nameLen >= r.GetNumRemainingBytes()) {
						SPLog("Ignoring a truncated Teams and Scores sub packet");
						return;
					}

					World::Team team;
					team.color = r.ReadIntColor();
					team.name = TruncateUTF8(StripControlChars(r.ReadString(nameLen + 1)),
					                         kMaxTeamNameBytes);
					entries.push_back(team);
				}

				for (int i = 0; i < numEntries; i++) {
					World::Team& team = world.GetTeam(i);
					team.color = entries[i].color;
					team.name = entries[i].name;
				}
				// A team an earlier Teams packet described and this one does not is
				// back to having no entry. State Data's own two teams are left as
				// they are: what it gave them is not kept.
				for (int i = std::max(numEntries, 2); i < world.GetNumTeamEntries(); i++)
					world.ResetTeam(i);
				world.SetTeamCounts(listed, numEntries);
			}

			void ApplyScores(NetPacketReader& r, World& world) {
				if (!HasSubPacketBytes(r, 4 + 1 + 1, "Teams and Scores"))
					return;

				const uint32_t target = r.ReadInt();
				const int numTeams = r.ReadByte();
				const int numPlayers = r.ReadByte();
				if (!HasSubPacketBytes(r, static_cast<std::size_t>(numTeams + numPlayers) * 5,
				                       "Teams and Scores"))
					return;

				world.SetScoreTarget(target);

				for (int i = 0; i < numTeams; i++) {
					const int id = r.ReadByte();
					const int score = static_cast<int32_t>(r.ReadInt());
					if (!world.IsSpectatorTeam(id))
						world.GetTeam(id).score = score;
				}

				for (int i = 0; i < numPlayers; i++) {
					const int id = r.ReadByte();
					const int score = static_cast<int32_t>(r.ReadInt());
					// Kept by id, for a player yet to be seen as for any other. The
					// server's own id is no player's.
					if (id != kServerPlayerId)
						world.GetPlayerPersistent(id).score = score;
				}
			}
		} // namespace

		void ApplyTeamsAndScoresPacket(NetPacketReader& r, World& world) {
			SPADES_MARK_FUNCTION();

			if (!HasSubPacketBytes(r, 1, "Teams and Scores"))
				return;

			switch (r.ReadByte()) { // sub packet id
				case TeamsAndScoresSubTeams: ApplyTeams(r, world); break;
				case TeamsAndScoresSubScores: ApplyScores(r, world); break;
				default:
					// An unknown sub packet belongs to a newer version of the extension.
					SPLog("Ignoring an unknown Teams and Scores sub packet");
					break;
			}
		}

		std::vector<char> EncodeTeamsAndScoresTeams(World& world) {
			const int numEntries = world.GetNumTeamEntries();
			if (numEntries == 0)
				return {};

			const int listed = world.IsSolo() ? 0 : world.GetNumListedTeams();

			std::vector<char> data{static_cast<char>(PacketTypeTeamsAndScores),
			                       static_cast<char>(TeamsAndScoresSubTeams)};
			data.push_back(static_cast<char>(listed));
			data.push_back(static_cast<char>(numEntries - world.GetNumListedTeams()));
			for (int i = 0; i < numEntries; i++) {
				const World::Team& team = world.GetTeam(i);
				data.push_back(static_cast<char>(team.color.z)); // B
				data.push_back(static_cast<char>(team.color.y)); // G
				data.push_back(static_cast<char>(team.color.x)); // R
				data.push_back(static_cast<char>(0xff)); // the name is UTF-8
				data.insert(data.end(), team.name.begin(), team.name.end());
				data.push_back(0);
			}
			return data;
		}

		std::vector<char> EncodeTeamsAndScoresScores(World* world) {
			std::vector<char> teams, players;
			int numTeams = 0, numPlayers = 0;

			if (world) {
				for (int i = 0; i < SPECTATOR_TEAM; i++) {
					const int score = world->GetTeam(i).score;
					if (score == 0)
						continue;
					WriteScore(teams, i, score);
					numTeams++;
				}
				// Neither id `255` has a score, so each count fits its byte.
				for (int i = 0; i < kServerPlayerId; i++) {
					const int score = world->GetPlayerPersistent(i).score;
					if (score == 0)
						continue;
					WriteScore(players, i, score);
					numPlayers++;
				}
			}

			std::vector<char> data{static_cast<char>(PacketTypeTeamsAndScores),
			                       static_cast<char>(TeamsAndScoresSubScores)};
			WriteInt(data, world ? world->GetScoreTarget() : 0);
			data.push_back(static_cast<char>(numTeams));
			data.push_back(static_cast<char>(numPlayers));
			data.insert(data.end(), teams.begin(), teams.end());
			data.insert(data.end(), players.begin(), players.end());
			return data;
		}
	} // namespace client
} // namespace spades
