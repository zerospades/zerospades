/*
 Copyright (c) 2013 yvt

 Portion of the code is based on Serverbrowser.cpp (Copyright (c) 2013 learn_more).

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

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <sstream>
#include <sys/stat.h>
#include <vector>

#include <json/json.h>

#include "Main.h"
#include "MainScreen.h"
#include "MainScreenHelper.h"
#include <Client/DemoRecorder.h>
#include <Core/FileManager.h>
#include <Core/IStream.h>
#include <Core/Settings.h>
#include <Core/TMPUtils.h>
#include <Core/Strings.h>
#include <Core/Thread.h>
#include <Gui/ServerListFetch.h>
#include <Gui/ServerListMerge.h>
#include <Gui/ServerLists.h>
#include <Gui/Utils/LanDiscovery.h>
#include <Gui/Utils/PingTester.h>
#include <ZeroSpades.h>

namespace spades {
	extern std::string g_pendingMapName;
	extern std::string g_pendingServerName;
	extern std::string g_pendingGameMode;

	class ServerItem {
		// NetClient::Connect
		std::string mName, mIp, mMap, mGameMode;
		std::string mCountry, mVersion;
		int mPing, mPlayers, mMaxPlayers;

		ServerItem(const std::string &name, const std::string &ip, const std::string &map,
				   const std::string &gameMode, const std::string &country,
				   const std::string &version, int ping, int players, int maxPlayers);

	public:
		static ServerItem* Create(const Json::Value& val);

		inline const std::string &GetName() const { return mName; }
		inline const std::string &GetAddress() const { return mIp; }
		inline const std::string &GetMapName() const { return mMap; }
		inline const std::string &GetGameMode() const { return mGameMode; }
		inline const std::string &GetCountryCode() const { return mCountry; }
		inline const std::string &GetVersion() const { return mVersion; }
		inline int GetPing() const { return mPing; }
		inline int GetNumPlayers() const { return mPlayers; }
		inline int GetMaxNumPlayers() const { return mMaxPlayers; }
	};

	ServerItem::ServerItem(const std::string &name, const std::string &ip, const std::string &map,
						   const std::string &gameMode, const std::string &country,
						   const std::string &version, int ping, int players, int maxPlayers)
		: mName(name),
		  mIp(ip),
		  mMap(map),
		  mGameMode(gameMode),
		  mCountry(country),
		  mVersion(version),
		  mPing(ping),
		  mPlayers(players),
		  mMaxPlayers(maxPlayers) {}

	ServerItem* ServerItem::Create(const Json::Value& val) {
		// The entry comes from the network: a field of the wrong type reads as
		// missing instead of throwing, which would lose the whole list.
		if (!val.isObject())
			return NULL;
		using gui::ServerListIdentifier;
		using gui::ServerListInt;
		using gui::ServerListPlayers;
		using gui::ServerListString;
		return new ServerItem(TrimSpaces(ServerListString(val, "name")), ServerListIdentifier(val),
		                      ServerListString(val, "map"), ServerListString(val, "game_mode"),
		                      ServerListString(val, "country"),
		                      ServerListString(val, "game_version"), ServerListInt(val, "latency"),
		                      ServerListPlayers(val, "players_current"),
		                      ServerListPlayers(val, "players_max"));
	}

	namespace gui {
		constexpr auto FAVORITE_PATH = "/favorite_servers.json";

		class MainScreenHelper::ServerListQuery final : public Thread {
			// Read on the UI thread when the query is made: the UI changes the
			// settings while the query runs.
			const std::vector<std::string> urls = GetServerListUrls();
			std::atomic<bool> givenUp{false};

			/** The servers of `lists` merged, as the server browser shows them,
			 *  but for the favorites, which are the UI thread's to tell. */
			std::unique_ptr<MainScreenServerList>
			Merge(const std::vector<Json::Value>& lists) const {
				auto resp = stmp::make_unique<MainScreenServerList>();
				for (const Json::Value& obj : MergeServerLists(lists)) {
					std::unique_ptr<ServerItem> srv{ServerItem::Create(obj)};
					if (srv) {
						resp->list.emplace_back(new MainScreenServerItem(srv.get(), false), false);
					}
				}
				return resp;
			}

		public:
			/**
			 * What the query has found and the UI thread has not taken yet. The
			 * query's own, so that one given up for another, which runs to its
			 * end all the same, is not taken for the new one.
			 */
			stmp::atomic_unique_ptr<MainScreenServerList> resultCell;

			/** Ends the download and leaves the query to delete itself: nothing
			 *  it found is wanted any more. */
			void GiveUp() {
				givenUp = true;
				MarkForAutoDeletion();
			}

			void Run() override {
				// Each list is shown as soon as it answers, merged with those
				// that answered before it, so that a slow one holds up nothing
				// but its own servers. They are kept by their place in `urls`,
				// whichever comes first, as earlier lists win where lists
				// disagree.
				std::map<std::size_t, Json::Value> arrived;
				const auto answered = [&arrived] {
					std::vector<Json::Value> lists;
					for (const auto& list : arrived)
						lists.push_back(list.second);
					return lists;
				};

				std::string error;
				try {
					DownloadServerLists(
					  urls, [&](std::size_t index, const ServerListDownload& download) {
						  if (!download.error.empty()) {
							  if (error.empty())
								  error = download.error;
							  return;
						  }
						  arrived[index] = download.servers;
						  auto resp = Merge(answered());
						  // One with no server would be taken for a failure.
						  if (resp->list.empty())
							  return;
						  resp->complete = false;
						  resultCell.store(std::move(resp));
					  },
					  &givenUp);
				} catch (std::exception& ex) {
					error = ex.what();
				} catch (...) {
					error = "Unknown error.";
				}

				if (givenUp)
					return;

				// What answered is kept whatever went wrong after it: the query
				// fails only if nothing did.
				std::unique_ptr<MainScreenServerList> resp;
				try {
					resp = Merge(answered());
				} catch (...) {
					resp = stmp::make_unique<MainScreenServerList>();
				}
				SPLog("Server lists merged: %u of %u answered, %u servers",
				      static_cast<unsigned>(arrived.size()), static_cast<unsigned>(urls.size()),
				      static_cast<unsigned>(resp->list.size()));
				if (arrived.empty())
					resp->message = error;
				resultCell.store(std::move(resp));
			}
		};

		MainScreenHelper::MainScreenHelper(MainScreen *scr) : mainScreen(scr), query(NULL) {
			SPADES_MARK_FUNCTION();
			LoadFavorites();
		}

		MainScreenHelper::~MainScreenHelper() {
			SPADES_MARK_FUNCTION();
			if (query)
				query->GiveUp();
		}

		void MainScreenHelper::Update() {
			if (pingTester)
				pingTester->Update();

			if (!lanDiscovery)
				return;
			lanDiscovery->Update();

			if (MergeLanServers())
				lanListChanged = true;
		}

		bool MainScreenHelper::MergeLanServers() {
			// There is nothing to add them to until a list of this query is shown.
			if (!result || !lanDiscovery)
				return false;

			bool added = false;
			for (const LanDiscoveryEntry& entry : lanDiscovery->GetServers()) {
				if (lanMerged.count(entry.address))
					continue;

				// Reuse the master list parser so the item is built the same way
				Json::Value obj(Json::objectValue);
				obj["name"] = entry.info.name;
				obj["identifier"] = entry.address;
				obj["map"] = entry.info.mapName;
				obj["game_mode"] = entry.info.gameMode;
				obj["country"] = "";
				obj["game_version"] = entry.info.gameVersion;
				obj["latency"] = entry.ping;
				obj["players_current"] = entry.info.numPlayers;
				obj["players_max"] = entry.info.maxPlayers;

				std::unique_ptr<ServerItem> srv{ServerItem::Create(obj)};
				if (!srv)
					continue;

				result->list.emplace_back(
				  new MainScreenServerItem(srv.get(), favorites.count(entry.address) >= 1),
				  false);
				lanMerged.insert(entry.address);
				added = true;

				// Let the ping tester refine the rough round-trip time
				if (pingTester)
					pingTester->AddTarget(entry.address);
			}
			return added;
		}

		bool MainScreenHelper::PollLanServers() {
			bool changed = lanListChanged;
			lanListChanged = false;
			return changed;
		}

		void MainScreenHelper::MainScreenDestroyed() {
			SPADES_MARK_FUNCTION();
			SaveFavorites();
			mainScreen = NULL;
		}

		void MainScreenHelper::LoadFavorites() {
			SPADES_MARK_FUNCTION();
			Json::Reader reader;

			if (spades::FileManager::FileExists(FAVORITE_PATH)) {
				std::string favs = spades::FileManager::ReadAllBytes(FAVORITE_PATH);
				Json::Value favorite_root;
				if (reader.parse(favs, favorite_root, false)) {
					for (const auto &fav : favorite_root) {
						if (fav.isString())
							favorites.insert(fav.asString());
					}
				}
			}
		}

		void MainScreenHelper::SaveFavorites() {
			SPADES_MARK_FUNCTION();
			Json::StyledWriter writer;
			Json::Value v(Json::ValueType::arrayValue);

			auto fobj = spades::FileManager::OpenForWriting(FAVORITE_PATH);
			for (const auto &favorite : favorites) {
				v.append(Json::Value(favorite));
			}

			fobj->Write(writer.write(v));
		}

		void MainScreenHelper::SetServerFavorite(std::string ip, bool favorite) {
			SPADES_MARK_FUNCTION();
			if (favorite) {
				favorites.insert(ip);
			} else {
				favorites.erase(ip);
			}

			if (result && !result->list.empty()) {
				auto entry = std::find_if(result->list.begin(), result->list.end(),
										  [&](const Handle<MainScreenServerItem> &entry) {
											  return entry->GetAddress() == ip;
										  });
				if (entry != result->list.end()) {
					(*entry)->SetFavorite(favorite);
				}
			}
		}

		bool MainScreenHelper::PollServerListState() {
			SPADES_MARK_FUNCTION();

			// Do we have a new result?
			auto newResult = query ? query->resultCell.take() : nullptr;
			if (newResult) {
				result = std::move(newResult);
				// The query does not know the favorites, which may change while
				// it runs.
				for (const auto& item : result->list)
					item->SetFavorite(favorites.count(item->GetAddress()) >= 1);

				// Lists still being downloaded will give another result.
				if (result->complete) {
					query->MarkForAutoDeletion();
					query = NULL;
				}

				// Start the ping measurement, or go on with it for the servers
				// that an earlier result of this query had
				if (!pingTester)
					pingTester.reset(new PingTester());
				for (const auto& item : result->list)
					pingTester->AddTarget(item->GetAddress());
				
				// The new list replaces the old one, so the LAN servers found so
				// far are added again, at once: they are in what is shown next.
				lanMerged.clear();
				MergeLanServers();
				lanListChanged = false;

				return true;
			}

			return false;
		}

		void MainScreenHelper::StartQuery() {
			// A query still waiting for a slow list is given up.
			if (query)
				query->GiveUp();
			result.reset();

			if (pingTester)
				pingTester.reset();
			
			// Look for servers on the local network while the master list loads
			lanDiscovery.reset(new LanDiscovery());
			lanDiscovery->Scan();
			lanMerged.clear();

			query = new ServerListQuery();
			query->Start();
		}

#include "Credits.inc" // C++11 raw string literal makes some tools (ex. xgettext, Xcode) misbehave

		std::string MainScreenHelper::GetCredits() {
			std::string html = credits;
			html = Replace(html, "${PACKAGE_STRING}", PACKAGE_STRING);
			return html;
		}

		std::vector<Handle<MainScreenServerItem>>
		MainScreenHelper::GetServerList(const std::string& sortKey, bool descending) {
			if (result == NULL) {
				return {};
			}

			using Item = const Handle<MainScreenServerItem> &;
			std::vector<Handle<MainScreenServerItem>> &lst = result->list;
			if (lst.empty())
				return {};

			auto compareFavorite = [&](Item x, Item y) -> stmp::optional<bool> {
				if (x->IsFavorite() && !y->IsFavorite()) {
					return true;
				} else if (!x->IsFavorite() && y->IsFavorite()) {
					return false;
				} else {
					return {};
				}
			};

			auto compareInts = [&](int x, int y) -> bool {
				if (descending) {
					return y < x;
				} else {
					return x < y;
				}
			};

			auto compareStrings = [&](const std::string &x0, const std::string &y0) -> bool {
				const auto &x = descending ? y0 : x0;
				const auto &y = descending ? x0 : y0;
				std::string::size_type t = 0;
				for (t = 0; t < x.length() && t < y.length(); ++t) {
					int xx = std::tolower(x[t]);
					int yy = std::tolower(y[t]);
					if (xx != yy) {
						return xx < yy;
					}
				}
				if (x.length() == y.length()) {
					return false;
				}
				return x.length() < y.length();
			};

			if (!sortKey.empty()) {
				if (sortKey == "Ping") {
					// Overwrite the master server's ping values
					// with those relative to the user for sorting
					for (auto& item : lst) {
						item->ping = GetServerPing(item->GetAddress());
						if (item->ping == -1)
							item->ping = std::numeric_limits<int>::max();
					}
					std::stable_sort(lst.begin(), lst.end(), [&](Item x, Item y) {
						return compareFavorite(x, y).value_or(
						  compareInts(x->GetPing(), y->GetPing()));
					});
				} else if (sortKey == "NumPlayers") {
					std::stable_sort(lst.begin(), lst.end(), [&](Item x, Item y) {
						return compareFavorite(x, y).value_or(
						  compareInts(x->GetNumPlayers(), y->GetNumPlayers()));
					});
				} else if (sortKey == "Name") {
					std::stable_sort(lst.begin(), lst.end(), [&](Item x, Item y) {
						return compareFavorite(x, y).value_or(
						  compareStrings(x->GetName(), y->GetName()));
					});
				} else if (sortKey == "MapName") {
					std::stable_sort(lst.begin(), lst.end(), [&](Item x, Item y) {
						return compareFavorite(x, y).value_or(
						  compareStrings(x->GetMapName(), y->GetMapName()));
					});
				} else if (sortKey == "GameMode") {
					std::stable_sort(lst.begin(), lst.end(), [&](Item x, Item y) {
						return compareFavorite(x, y).value_or(
						  compareStrings(x->GetGameMode(), y->GetGameMode()));
					});
				} else if (sortKey == "Protocol") {
					std::stable_sort(lst.begin(), lst.end(), [&](Item x, Item y) {
						return compareFavorite(x, y).value_or(
						  compareStrings(x->GetProtocol(), y->GetProtocol()));
					});
				} else if (sortKey == "Country") {
					std::stable_sort(lst.begin(), lst.end(), [&](Item x, Item y) {
						return compareFavorite(x, y).value_or(
						  compareStrings(x->GetCountry(), y->GetCountry()));
					});
				} else {
					SPRaise("Invalid sort key: %s", sortKey.c_str());
				}
			}

			return lst;
		}

		int MainScreenHelper::GetServerPing(std::string address) {
			if (!pingTester)
				return -1;

			auto result = pingTester->GetTargetResult(address);
			if (!result)
				return -1;

			return result.get().ping.value_or(-1);
		}

		std::string MainScreenHelper::ConnectServer(std::string hostname, int protocolVersion,
													 std::string mapName) {
			if (mainScreen == NULL) {
				return "mainScreen == NULL";
			}
			g_pendingMapName = mapName;
			g_pendingServerName = hostname; // fallback: use address as server name
			g_pendingGameMode.clear();      // never carry over the previous server's mode
			if (result) {
				for (const auto& item : result->list) {
					if (item->GetAddress() == hostname) {
						g_pendingServerName = item->GetName(); // prefer human-readable name
						g_pendingGameMode = item->GetGameMode();
						if (g_pendingMapName.empty())
							g_pendingMapName = item->GetMapName(); // resolve from cached list
						break;
					}
				}
			}
			return mainScreen->Connect(ServerAddress(
			  hostname, protocolVersion == 3 ? ProtocolVersion::v075 : ProtocolVersion::v076));
		}

		std::string MainScreenHelper::GetServerListQueryMessage() {
			if (result == NULL)
				return "";
			return result->message;
		}

		std::vector<std::string> MainScreenHelper::GetDemoList() {
			return client::DemoRecorder::ListRecordings();
		}

		int64_t MainScreenHelper::GetDemoFileSize(const std::string& filename) {
			try {
				auto stream = FileManager::OpenForReading(filename.c_str());
				return static_cast<int64_t>(stream->GetLength());
			} catch (...) {
				return -1;
			}
		}

		std::string MainScreenHelper::PlayDemo(const std::string& filename) {
			if (mainScreen == NULL)
				return "mainScreen == NULL";
			return mainScreen->PlayDemo(filename);
		}

		std::string MainScreenHelper::OpenEditor(const std::string& path, bool isNew,
		                                         SoftwareCursor* cursor) {
			if (mainScreen == NULL)
				return "mainScreen == NULL";
			return mainScreen->OpenEditor(path, isNew, cursor);
		}

		bool MainScreenHelper::DeleteDemo(const std::string& filename) {
			return FileManager::RemoveFile(filename.c_str());
		}

		bool MainScreenHelper::RenameDemo(const std::string& oldName, const std::string& newName) {
			return FileManager::RenameFile(oldName.c_str(), newName.c_str());
		}

		bool MainScreenHelper::ShouldOpenModsTab() { return spades::g_openModsTab; }
		bool MainScreenHelper::IsTryingMod() { return spades::g_tryMod; }
		void MainScreenHelper::RelaunchForMods() { spades::RelaunchForMods(); }

		ModApplyResult MainScreenHelper::ApplyMods(std::vector<ModFailure>& failures,
		                                           std::string& error) {
			if (mainScreen == NULL) {
				error = _Tr("MainScreen", "The main screen is gone.");
				return ModApplyResult::Refused;
			}
			return ModOverlay::GetInstance().Apply(*mainScreen->GetRenderer(),
			                                       *mainScreen->GetAudioDevice(), failures, error);
		}

		std::string MainScreenHelper::GetPendingErrorMessage() {
			std::string s = errorMessage;
			errorMessage.clear();
			return s;
		}

		MainScreenServerList::~MainScreenServerList() {}

		MainScreenServerItem::MainScreenServerItem(ServerItem *item, bool favorite) {
			SPADES_MARK_FUNCTION();
			name = item->GetName();
			address = item->GetAddress();
			mapName = item->GetMapName();
			gameMode = item->GetGameMode();
			country = item->GetCountryCode();
			protocol = item->GetVersion();
			ping = item->GetPing();
			numPlayers = item->GetNumPlayers();
			maxPlayers = item->GetMaxNumPlayers();
			this->favorite = favorite;
		}

		MainScreenServerItem::~MainScreenServerItem() { SPADES_MARK_FUNCTION(); }
	} // namespace gui
} // namespace spades
