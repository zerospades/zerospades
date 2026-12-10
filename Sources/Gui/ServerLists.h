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
		 * A server list the client knows of: where it is downloaded from, and
		 * whether it is. One that is turned off stays known, so that it is not
		 * taken for a new one and turned back on (see `MigrateServerLists`).
		 */
		struct ServerListEntry {
			std::string url;
			bool enabled;

			bool operator==(const ServerListEntry& o) const {
				return url == o.url && enabled == o.enabled;
			}
		};

		/**
		 * Whether `url` can be a server list's: `http://` or `https://` and a
		 * host, with nothing in it that would not survive `FormatServerLists`
		 * (a space parts two lists, and a list starts with no `-`).
		 */
		bool IsServerListUrl(const std::string& url);

		/**
		 * The host of a server list's URL, and its port if it names one: what a
		 * list is shown as where the whole URL would not fit.
		 */
		std::string ServerListHost(const std::string& url);

		/**
		 * The server lists `setting` holds: URLs parted by spaces, in the order
		 * they are merged in, one turned off written with a `-` before it.
		 * What is no server list's URL is dropped, and so is a URL given again.
		 */
		std::vector<ServerListEntry> ParseServerLists(const std::string& setting);

		/** `lists` as `ParseServerLists` reads them. */
		std::string FormatServerLists(const std::vector<ServerListEntry>& lists);

		/**
		 * `lists`, and after them each of `known` that is not among them yet,
		 * as `known` has it. One already there is left as it is, turned off or
		 * on: this is how a new version brings the lists it knows without
		 * undoing what the player chose.
		 */
		std::vector<ServerListEntry>
		WithKnownServerLists(std::vector<ServerListEntry> lists,
		                     const std::vector<ServerListEntry>& known);

		/** The server lists this version is built with, in the order they are merged in. */
		const std::vector<std::string>& BuiltInServerListUrls();

		/**
		 * The server lists of `cl_zsServerLists`, the one setting that says which
		 * there are and which are downloaded. Read and written on the UI thread.
		 */
		std::vector<ServerListEntry> GetServerLists();
		/** Those of them that are turned on. */
		std::vector<std::string> GetEnabledServerListUrls();
		/** Turns the list at `url` on or off; nothing if there is no such list. */
		void SetServerListEnabled(const std::string& url, bool enabled);
		/**
		 * Adds the list at `url`, turned on, or turns it on if it is there
		 * already. False, with nothing changed, if `url` is no server list's.
		 */
		bool AddServerList(const std::string& url);

		/**
		 * Brings `cl_zsServerLists` every server list that is known and not in
		 * it yet: the built-in ones, and what the settings OpenSpades reads from
		 * the same file (`cl_serverListUrl`, `cl_serverListUrlFallback`) name,
		 * which are never written. Lists already in the setting keep their
		 * state, so one that was turned off stays off.
		 *
		 * With `importLegacy`, for a configuration no version with this setting
		 * has run on, the lists of the settings that came before it are taken
		 * over too: those of `cl_zsServerListUrls` turned on, those of
		 * `cl_zsServerListsExcluded` turned off.
		 */
		void MigrateServerLists(bool importLegacy);

		/**
		 * Runs what a configuration needs when a newer version than any before
		 * first starts on it, then records that version (`cl_zsLastVersion`).
		 * Call once the settings are loaded, before anything reads them.
		 */
		void RunVersionMigrations();

		/**
		 * Checks, without the network or the settings, how server lists are
		 * read, written, brought up to date and merged. Prints what fails and
		 * returns the number of failures.
		 */
		int CheckServerLists();
	} // namespace gui
} // namespace spades
