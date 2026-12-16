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

#pragma once

#include <string>
#include <vector>

namespace spades {
	namespace gui {
		/**
		 * A server list the client downloads: where from, and whether it is one
		 * this version is built with. Those are always downloaded and cannot be
		 * removed; the others are the player's own, added and removed in Setup.
		 */
		struct ServerListEntry {
			std::string url;
			bool builtIn;
		};

		/**
		 * Whether `url` can be a server list's: `http://` or `https://` and a
		 * host, with no space in it, as spaces part the lists of the setting.
		 */
		bool IsServerListUrl(const std::string& url);

		/**
		 * Whether two URLs are the same server list's: the same host, whatever
		 * its case, and the same path after it, over `http` or `https` and with
		 * or without a slash at the end. A list is known once, by the first URL
		 * it was given with.
		 */
		bool SameServerList(const std::string& a, const std::string& b);

		/**
		 * The host of a server list's URL, and its port if it names one: what a
		 * list is shown as where the whole URL would not fit.
		 */
		std::string ServerListHost(const std::string& url);

		/**
		 * Every server list downloaded: the built-in ones, then the player's
		 * own, those of `cl_zsServerLists`. Read and written on the UI thread.
		 */
		std::vector<ServerListEntry> GetServerLists();
		/** Their URLs, in the same order. */
		std::vector<std::string> GetServerListUrls();
		/**
		 * Adds the list at `url` to the player's own. False, with nothing
		 * changed, if `url` is no server list's or the list is there already,
		 * built in or the player's.
		 */
		bool AddServerList(const std::string& url);
		/** Removes the list at `url` from the player's own; nothing if it is not one. */
		void RemoveServerList(const std::string& url);

		/** Whether a server list works, as its last download found. */
		struct ServerListStatus {
			enum class State {
				Unknown,     // not downloaded since the program started
				Checking,    // being downloaded, to find out
				Working,     // it gave `servers` servers
				Unreachable, // nothing answered at its address
				Invalid,     // what answered is no server list
			};
			State state = State::Unknown;
			int servers = 0;
		};

		/** The status of the list at `url`. Safe to call from any thread. */
		ServerListStatus GetServerListStatus(const std::string& url);
		/** Records it, as whoever downloads a list does. Safe to call from any thread. */
		void SetServerListStatus(const std::string& url, const ServerListStatus& status);

	} // namespace gui
} // namespace spades
