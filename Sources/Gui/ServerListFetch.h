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

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include <json/json.h>

namespace spades {
	namespace gui {
		/** What downloading one server list gave. */
		struct ServerListDownload {
			std::string url;
			/** Why the list could not be used; empty if it could. */
			std::string error;
			/** The servers of the list, an array; null if it could not be used. */
			Json::Value servers;
		};

		/**
		 * Downloads the server lists at `urls`, all at the same time, so that a
		 * dead one costs no more time than a single request does, and returns
		 * what each gave, in the same order. A list that fails only leaves
		 * itself out. Records the status of each (see `GetServerListStatus`).
		 *
		 * Blocks until every list has answered or timed out: call from a thread
		 * that may wait. Throws if the requests cannot be made or carried on,
		 * which may be after `arrived` was called for some lists.
		 *
		 * With `arrived`, it is called on that thread with each list as soon
		 * as it is known what it gave, and with its place in `urls`: a slow
		 * list does not keep the others from being used meanwhile.
		 *
		 * With `stop`, the download ends shortly after it is set, by any
		 * thread: the lists not yet known are dropped, with no status recorded
		 * and no call of `arrived`, and are left empty in what is returned.
		 */
		std::vector<ServerListDownload>
		DownloadServerLists(const std::vector<std::string>& urls,
		                    const std::function<void(std::size_t, const ServerListDownload&)>&
		                      arrived = nullptr,
		                    const std::atomic<bool>* stop = nullptr);

		/**
		 * Downloads the server list at `url` in the background, only to record
		 * whether it works: its status is `Checking` until it is known. Nothing
		 * if it is being checked already.
		 */
		void CheckServerList(const std::string& url);
	} // namespace gui
} // namespace spades
