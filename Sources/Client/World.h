/*
 Copyright (c) 2013 yvt
 based on code of pysnip (c) Mathias Kaerlev 2011-2012.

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
 along with OpenSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

#pragma once

#include <algorithm>
#include <array>
#include <list>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "GameConstants.h"
#include "GameMapWrapper.h"
#include <Core/Debug.h>
#include <Core/Math.h>
#include <Core/RefCountedObject.h>
#include <Core/TMPUtils.h>

namespace spades {
	namespace client {
		class GameMap;
		class GameMapWrapper;
		class Player;
		class IWorldListener;
		class Grenade;
		class IGameMode;
		class HitTestDebugger;
		struct GameProperties;

		/** One slot per possible player id byte, so a raw id indexes safely. Slot `255`
		 * stays empty: Player Limit reserves that id for the server. */
		constexpr std::size_t NumPlayerSlots = 256;

		class World {
		public:
			struct Team {
				IntVector3 color;
				std::string name;
				/** Set by the server alone, through Teams and Scores. */
				int score = 0;
			};
			/** The team id of the spectators. Every other id up to it can be a team
			 * when Teams and Scores is negotiated. */
			static constexpr int SpectatorTeamId = 255;
			struct PlayerPersistent {
				std::string name;
				int score;
				PlayerPersistent() : score(0) { ; }
			};

		private:
			IWorldListener* listener = nullptr;

			std::unique_ptr<IGameMode> mode;

			Handle<GameMap> map;
			std::unique_ptr<GameMapWrapper> mapWrapper;
			float time = 0.0F;
			IntVector3 fogColor;
			/** One slot per team id byte. Without Teams and Scores only `0` and `1`
			 * are teams, and every other id shares the spectators' slot. */
			std::array<Team, 256> teams;

			// Teams and Scores
			bool teamsAndScores = false;
			int numListedTeams = 2;
			int numTeamEntries = 0;
			unsigned int scoreTarget = 0;

			std::shared_ptr<GameProperties> gameProperties;

			std::array<std::unique_ptr<Player>, NumPlayerSlots> players;
			std::array<PlayerPersistent, NumPlayerSlots> playerPersistents;
			stmp::optional<int> localPlayerIndex;

			std::list<std::unique_ptr<Grenade>> grenades;
			std::unique_ptr<HitTestDebugger> hitTestDebugger;

			std::unordered_map<CellPos, spades::IntVector3, CellPosHash> createdBlocks;
			std::unordered_set<CellPos, CellPosHash> destroyedBlocks;

			std::multimap<float, IntVector3> damagedBlocksQueue;
			std::unordered_map<IntVector3, std::multimap<float, IntVector3>::iterator>
			  damagedBlocksQueueMap;

			void ApplyBlockActions();

		public:
			World(const std::shared_ptr<GameProperties>&);
			~World();
			const Handle<GameMap>& GetMap() { return map; }
			GameMapWrapper& GetMapWrapper() { return *mapWrapper; }
			float GetTime() { return time; }
			int GetTimeMS() { return (int)(time * 1000); }

			/** Returns a non-null reference to `GameProperties`. */
			const std::shared_ptr<GameProperties>& GetGameProperties() { return gameProperties; }

			void SetMap(Handle<GameMap>);

			IntVector3 GetFogColor() { return fogColor; }
			void SetFogColor(IntVector3 v) { fogColor = v; }

			/** Steps player physics and game logic. Must be driven at the fixed
			 * rate the server simulates at, or the client will diverge from it. */
			void UpdatePlayers(float dt);
			/** Advances view-only orientation smoothing for remote players. Safe to
			 * drive at any rate; it affects presentation, not simulation. */
			void UpdatePlayersSmooth(float dt);
			void Advance(float dt);

			void AddGrenade(std::unique_ptr<Grenade>);
			const std::list<std::unique_ptr<Grenade>>& GetAllGrenades() { return grenades; }

			void MarkBlockForRegeneration(const IntVector3& blockLocation);
			void UnmarkBlockForRegeneration(const IntVector3& blockLocation);

			int CubeLineCount(IntVector3 v1, IntVector3 v2);
			std::vector<IntVector3> CubeLine(IntVector3 v1, IntVector3 v2, int maxLength);

			stmp::optional<Player&> GetPlayer(unsigned int i) {
				SPAssert(i < players.size());
				return players[i].get();
			}

			void SetPlayer(int i, std::unique_ptr<Player> p);

			/**
			 * Get the object containing data specific to the current game mode.
			 * Can be `{}` if the game mode is not specified yet.
			 */
			stmp::optional<IGameMode&> GetMode() { return mode.get(); }
			void SetMode(std::unique_ptr<IGameMode>);

			Team& GetTeam(int t) {
				if (t < 0 || IsSpectatorTeam(t))
					return teams[SpectatorTeamId];
				return teams[t];
			}
			std::string GetTeamName(int t) { return GetTeam(t).name; }
			IntVector3 GetTeamColor(int t) { return GetTeam(t).color; }

			/** Returns true if the team is a zombie team, i.e. its name is "Zombie" or "Zombies" (case-insensitive). */
			bool IsTeamZombie(int t);

			bool IsModeFFA();

			/** Whether the Teams and Scores extension is negotiated: the server then
			 * sets every score, and any team id but the spectators' is a team. */
			bool HasTeamsAndScores() const { return teamsAndScores; }
			void SetTeamsAndScores(bool enabled);

			bool IsSpectatorTeam(int t) const {
				return teamsAndScores ? t == SpectatorTeamId : t >= 2;
			}

			/** The Teams packet: `listed` teams on the scoreboard, `0` for `SOLO`,
			 * out of `entries` teams that were given a colour and a name. */
			void SetTeamCounts(int listed, int entries) {
				numListedTeams = listed;
				numTeamEntries = entries;
			}
			/** How many teams the Teams packet described; `0` without one. */
			int GetNumTeamEntries() const { return numTeamEntries; }
			/** How many teams the scoreboard lists. `SOLO` lists its one team. */
			int GetNumListedTeams() const { return std::max(numListedTeams, 1); }
			bool IsTeamListed(int t) const { return t >= 0 && t < GetNumListedTeams(); }
			/** A team whose players the scoreboard, and the join and leave messages,
			 * leave out. The spectators are not one. */
			bool IsTeamUnlisted(int t) const { return !IsSpectatorTeam(t) && !IsTeamListed(t); }
			/** `SOLO`: the players of team `0` are nobody's teammates. */
			bool IsSolo() const { return teamsAndScores && numListedTeams == 0; }
			bool AreTeammates(int t1, int t2) const { return t1 == t2 && !(IsSolo() && t1 == 0); }

			/** The score that wins, shown only. `0`: none. */
			unsigned int GetScoreTarget() const { return scoreTarget; }
			void SetScoreTarget(unsigned int target) { scoreTarget = target; }

			PlayerPersistent& GetPlayerPersistent(int index);
			std::string GetPlayerName(int index) { return GetPlayerPersistent(index).name; }
			int GetPlayerScore(int index) { return GetPlayerPersistent(index).score; }

			void CreateBlock(IntVector3 pos, IntVector3 color);
			void DestroyBlock(std::vector<IntVector3>& pos);

			struct WeaponRayCastResult {
				bool hit, startSolid;
				stmp::optional<int> playerId;
				IntVector3 blockPos;
				Vector3 hitPos;
				hitTag_t hitFlag;
			};

			WeaponRayCastResult WeaponRayCast(Vector3 startPos, Vector3 dir,
											  stmp::optional<int> excludePlayerId);

			size_t GetNumPlayerSlots() { return players.size(); }
			size_t GetNumPlayers();

			stmp::optional<int> GetLocalPlayerIndex() { return localPlayerIndex; }
			void SetLocalPlayerIndex(stmp::optional<int> p) { localPlayerIndex = p; }

			/** Get the local player. Can be `nullptr`. */
			stmp::optional<Player&> GetLocalPlayer() {
				if (!GetLocalPlayerIndex())
					return {};
				return GetPlayer(*GetLocalPlayerIndex());
			}

			/** Can be `nullptr`. */
			HitTestDebugger* GetHitTestDebugger();

			void SetListener(IWorldListener* newListener) { listener = newListener; }
			IWorldListener* GetListener() { return listener; }
		};
	} // namespace client
} // namespace spades
