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
 along with OpenSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

#pragma once

#include <unordered_set>
#include <vector>
#include <memory>

#include <Core/RefCountedObject.h>

namespace spades {
	class ServerItem;
	class PingTester;
	class LanDiscovery;
	namespace gui {
		class MainScreen;
		class SoftwareCursor;

		class MainScreenServerItem : public RefCountedObject {
			friend class MainScreenHelper;
			std::string name;
			std::string address;
			std::string mapName;
			std::string gameMode;
			std::string country;
			std::string protocol;
			int ping;
			int numPlayers;
			int maxPlayers;
			bool favorite;
			
		protected:
			~MainScreenServerItem();

		public:
			MainScreenServerItem(ServerItem *, bool favorite);

			std::string GetName() const { return name; }
			std::string GetAddress() const { return address; }
			std::string GetMapName() const { return mapName; }
			std::string GetGameMode() const { return gameMode; }
			std::string GetCountry() const { return country; }
			std::string GetProtocol() const { return protocol; }
			/** Ping seen from *the master server*. */
			int GetPing() const { return ping; }
			int GetNumPlayers() const { return numPlayers; }
			int GetMaxPlayers() const { return maxPlayers; }
			bool IsFavorite() const { return favorite; }
			void SetFavorite(bool favorite) { this->favorite = favorite; }
		};

		struct MainScreenServerList {
			std::vector<Handle<MainScreenServerItem>> list;
			std::string message;
			/** False while lists that have not answered yet may still add to it. */
			bool complete = true;

			~MainScreenServerList();
		};

		class MainScreenHelper : public RefCountedObject {
			friend class MainScreen;
			class ServerListQuery;

			std::unique_ptr<PingTester> pingTester;
			MainScreen *mainScreen;
			std::unique_ptr<MainScreenServerList> result;
			ServerListQuery *query;
			std::string errorMessage;
			std::unordered_set<std::string> favorites;
			
			std::unique_ptr<LanDiscovery> lanDiscovery;
			/** Addresses of LAN servers already added to the current `result`. */
			std::unordered_set<std::string> lanMerged;
			/** Set when `Update()` added a LAN server to `result`. */
			bool lanListChanged = false;

			void Update();
			/** Adds the LAN servers found and not yet in `result`; whether it added any. */
			bool MergeLanServers();

		protected:
			~MainScreenHelper();

		public:
			MainScreenHelper(MainScreen *scr);
			void MainScreenDestroyed();

			void LoadFavorites();
			void SaveFavorites();
			void SetServerFavorite(std::string ip, bool favorite);

			bool PollServerListState();
			/** Returns `true` once after a LAN server was added to the list. */
			bool PollLanServers();
			void StartQuery();
			std::vector<Handle<MainScreenServerItem>> GetServerList(const std::string& sortKey,
			                                                        bool descending);
			std::string GetServerListQueryMessage();
			int GetServerPing(std::string address);
			std::string ConnectServer(std::string hostname, int protocolVersion, std::string mapName = "");
			std::string GetPendingErrorMessage();
			/** Whether this start was made for something else than the menus: a
			 *  file, a server, a mod to try, or the Mods tab after a restart. */
			bool StartedForSomethingElse() const;
			/** Set by the main menu on every frame it is shown with no dialog
			 *  before it, and cleared by the main screen once read. */
			bool menuIdle = false;
			/** Whether the question about opening links and files has been
			 *  dealt with for this run: answered, or not to be asked. It
			 *  outlives the menus, which are rebuilt when the window changes. */
			bool fileTypesQuestionSettled = false;

			std::string GetCredits();

			std::vector<std::string> GetDemoList();
			std::string PlayDemo(const std::string& filename);
			std::string OpenEditor(const std::string& path, bool isNew, SoftwareCursor* cursor = nullptr);
			int64_t GetDemoFileSize(const std::string& filename);
			bool DeleteDemo(const std::string& filename);
			bool RenameDemo(const std::string& oldName, const std::string& newName);

			bool ShouldOpenModsTab();
			bool IsTryingMod();
			void RelaunchForMods();
		};
	}
}
