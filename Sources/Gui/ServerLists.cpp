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
 along with ZeroSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

#include "ServerLists.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <sstream>

#include <Core/Settings.h>

// The player's own server lists, parted by spaces (see `ParseServerLists`).
// The built-in ones are not in it: they come with the program, so that a
// version that adds or drops one does so for every configuration. Prefixed
// `zs`, as every setting OpenSpades does not have.
DEFINE_SPADES_SETTING(cl_zsServerLists, "");

namespace spades {
	namespace gui {
		namespace {
			/**
			 * Every server list known to be live, each over HTTPS, as all of
			 * them offer it: a tampered response cannot then rename a server or
			 * change the game version used to join it. One that is only served
			 * over plain HTTP would go after the others, as earlier lists win
			 * when lists disagree on more than a player count (see
			 * `MergeServerLists`). They are no setting's: what is here is what
			 * every configuration downloads, before the player's own lists.
			 */
			const char* const kBuiltInServerLists[] = {
			  // A mirror of Build and Shoot's.
			  "https://checkpoint.aos.coffee/serverlist.json",
			  // Build and Shoot's master; caps capacity at 32.
			  "https://services.buildandshoot.com/serverlist.json",
			  // LSd's author's master, which LSd servers announce to; reports real
			  // capacity, up to 254 players.
			  "https://notaburner.mooo.com/serverlist.json",
			};

			std::vector<std::string> SplitOnSpaces(const std::string& text) {
				std::vector<std::string> words;
				std::istringstream in(text);
				std::string word;
				while (in >> word)
					words.push_back(word);
				return words;
			}

			/**
			 * What tells one server list from another: its host, in lower case,
			 * and what follows it, with no scheme and no slash at the end.
			 */
			std::string ListIdentity(const std::string& url) {
				const std::size_t scheme = url.find("://");
				const std::size_t hostAt = scheme == std::string::npos ? 0 : scheme + 3;
				const std::size_t hostEnd = std::min(url.find_first_of("/?#", hostAt), url.size());
				std::string identity = url.substr(hostAt, hostEnd - hostAt);
				for (char& c : identity)
					c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				std::string rest = url.substr(hostEnd);
				if (rest.find_first_of("?#") == std::string::npos) {
					while (!rest.empty() && rest.back() == '/')
						rest.pop_back();
				}
				return identity + rest;
			}

			bool HasUrl(const std::vector<std::string>& urls, const std::string& url) {
				return std::any_of(urls.begin(), urls.end(), [&](const std::string& other) {
					return SameServerList(other, url);
				});
			}

			bool IsBuiltIn(const std::string& url) {
				return std::any_of(std::begin(kBuiltInServerLists), std::end(kBuiltInServerLists),
				                   [&](const char* builtIn) { return SameServerList(builtIn, url); });
			}

			/**
			 * The player's own server lists that `setting` holds: URLs parted
			 * by spaces, in the order they are merged in. Dropped are what is
			 * no server list's URL, a list given again (see `SameServerList`)
			 * and a built-in list, which is no setting's to hold.
			 */
			std::vector<std::string> ParseServerLists(const std::string& setting) {
				std::vector<std::string> urls;
				for (const std::string& url : SplitOnSpaces(setting)) {
					if (IsServerListUrl(url) && !IsBuiltIn(url) && !HasUrl(urls, url))
						urls.push_back(url);
				}
				return urls;
			}

			std::vector<std::string> OwnServerLists() {
				return ParseServerLists(cl_zsServerLists.CString());
			}

			void StoreOwnServerLists(const std::vector<std::string>& urls) {
				std::string setting;
				for (const std::string& url : urls) {
					if (!setting.empty())
						setting += ' ';
					setting += url;
				}
				cl_zsServerLists = setting;
			}
		} // namespace

		bool IsServerListUrl(const std::string& url) {
			std::size_t hostAt;
			if (url.compare(0, 7, "http://") == 0)
				hostAt = 7;
			else if (url.compare(0, 8, "https://") == 0)
				hostAt = 8;
			else
				return false;
			if (hostAt >= url.size() || url[hostAt] == '/')
				return false;
			// Spaces part the lists of the setting; control bytes have no place
			// in a URL either.
			return std::none_of(url.begin(), url.end(), [](char c) {
				return static_cast<unsigned char>(c) <= 0x20 || c == 0x7F;
			});
		}

		namespace {
			/** What is known of how each list works, by its URL, for any thread. */
			struct StatusBoard {
				std::mutex mutex;
				std::map<std::string, ServerListStatus> statuses;
			};

			// Never unmade: a download may still record into it while the
			// program exits.
			StatusBoard& Statuses() {
				static StatusBoard* const board = new StatusBoard();
				return *board;
			}
		} // namespace

		ServerListStatus GetServerListStatus(const std::string& url) {
			StatusBoard& board = Statuses();
			std::lock_guard<std::mutex> lock{board.mutex};
			const auto it = board.statuses.find(url);
			return it == board.statuses.end() ? ServerListStatus() : it->second;
		}

		void SetServerListStatus(const std::string& url, const ServerListStatus& status) {
			StatusBoard& board = Statuses();
			std::lock_guard<std::mutex> lock{board.mutex};
			board.statuses[url] = status;
		}

		bool SameServerList(const std::string& a, const std::string& b) {
			return ListIdentity(a) == ListIdentity(b);
		}

		std::string ServerListHost(const std::string& url) {
			const std::size_t scheme = url.find("://");
			const std::size_t hostAt = scheme == std::string::npos ? 0 : scheme + 3;
			return url.substr(hostAt, url.find_first_of("/?#", hostAt) - hostAt);
		}

		std::vector<ServerListEntry> GetServerLists() {
			std::vector<ServerListEntry> lists;
			for (const std::string& url : kBuiltInServerLists)
				lists.push_back({url, true});
			for (const std::string& url : OwnServerLists())
				lists.push_back({url, false});
			return lists;
		}

		std::vector<std::string> GetServerListUrls() {
			std::vector<std::string> urls(std::begin(kBuiltInServerLists),
			                              std::end(kBuiltInServerLists));
			for (const std::string& url : OwnServerLists())
				urls.push_back(url);
			return urls;
		}

		bool AddServerList(const std::string& url) {
			if (!IsServerListUrl(url) || IsBuiltIn(url))
				return false;
			std::vector<std::string> urls = OwnServerLists();
			if (HasUrl(urls, url))
				return false;
			urls.push_back(url);
			StoreOwnServerLists(urls);
			return true;
		}

		void RemoveServerList(const std::string& url) {
			std::vector<std::string> urls = OwnServerLists();
			urls.erase(std::remove(urls.begin(), urls.end(), url), urls.end());
			StoreOwnServerLists(urls);
		}

	} // namespace gui
} // namespace spades
