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
#include <cstdio>
#include <sstream>

#include <Core/Debug.h>
#include <Core/Settings.h>
#include <Gui/ServerListMerge.h>
#include <Gui/UpdateChecker.h>

// What OpenSpades reads from the same SPConfig.cfg: one URL each. Read here for
// a list a player set there; never written, so that OpenSpades finds them as it
// left them.
DEFINE_SPADES_SETTING(cl_serverListUrl, "http://services.buildandshoot.com/serverlist.json");
DEFINE_SPADES_SETTING(cl_serverListUrlFallback, "https://checkpoint.aos.coffee/serverlist.json");
// Every server list known, parted by spaces, one turned off with a `-` before
// it (see `ParseServerLists`). Empty until `MigrateServerLists` fills it, which
// keeps the built-in lists in one place. Prefixed `zs`, as every setting
// OpenSpades does not have.
DEFINE_SPADES_SETTING(cl_zsServerLists, "");
// The highest version that has run on this configuration (see
// `RunVersionMigrations`); empty if none that records it has.
DEFINE_SPADES_SETTING(cl_zsLastVersion, "");

namespace spades {
	namespace gui {
		namespace {
			/**
			 * Every server list known to be live. Earlier ones win when lists
			 * disagree on more than a player count (see `MergeServerLists`), so
			 * those served over HTTPS come first: a tampered plain-HTTP response
			 * cannot then rename a server or change the game version used to
			 * join it. One added here reaches a configuration the first time a
			 * version higher than any before runs on it.
			 */
			const char* const kBuiltInServerLists[] = {
			  // A mirror of Build and Shoot's, over HTTPS.
			  "https://checkpoint.aos.coffee/serverlist.json",
			  // Build and Shoot's master; caps capacity at 32. Plain HTTP only.
			  "http://services.buildandshoot.com/serverlist.json",
			  // LSd's author's master, which LSd servers announce to; reports real
			  // capacity, up to 254 players.
			  "https://66.135.15.57/serverlist.json",
			};

			// The settings `cl_zsServerLists` took over from. No longer settings
			// of this client: read by name where a configuration still has them.
			const char* const kLegacyOwnListsSetting = "cl_zsServerListUrls";
			const char* const kLegacyExcludedListsSetting = "cl_zsServerListsExcluded";

			const char kDisabledMark = '-';

			std::vector<std::string> SplitOnSpaces(const std::string& text) {
				std::vector<std::string> words;
				std::istringstream in(text);
				std::string word;
				while (in >> word)
					words.push_back(word);
				return words;
			}

			bool HasUrl(const std::vector<ServerListEntry>& lists, const std::string& url) {
				return std::any_of(lists.begin(), lists.end(),
				                   [&](const ServerListEntry& e) { return e.url == url; });
			}

			/** The value of a setting this client no longer has, if the
			 *  configuration does; reading it by handle would add it to one
			 *  that does not. */
			std::string LegacySetting(const char* name) {
				const std::vector<std::string> names = Settings::GetInstance()->GetAllItemNames();
				if (std::find(names.begin(), names.end(), name) == names.end())
					return {};
				return static_cast<std::string>(Settings::ItemHandle(name, nullptr));
			}

			void StoreServerLists(const std::vector<ServerListEntry>& lists) {
				cl_zsServerLists = FormatServerLists(lists);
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

		std::string ServerListHost(const std::string& url) {
			const std::size_t scheme = url.find("://");
			const std::size_t hostAt = scheme == std::string::npos ? 0 : scheme + 3;
			return url.substr(hostAt, url.find_first_of("/?#", hostAt) - hostAt);
		}

		std::vector<ServerListEntry> ParseServerLists(const std::string& setting) {
			std::vector<ServerListEntry> lists;
			for (const std::string& word : SplitOnSpaces(setting)) {
				const bool disabled = word[0] == kDisabledMark;
				const std::string url = disabled ? word.substr(1) : word;
				if (IsServerListUrl(url) && !HasUrl(lists, url))
					lists.push_back({url, !disabled});
			}
			return lists;
		}

		std::string FormatServerLists(const std::vector<ServerListEntry>& lists) {
			std::string setting;
			for (const ServerListEntry& list : lists) {
				if (!setting.empty())
					setting += ' ';
				if (!list.enabled)
					setting += kDisabledMark;
				setting += list.url;
			}
			return setting;
		}

		std::vector<ServerListEntry>
		WithKnownServerLists(std::vector<ServerListEntry> lists,
		                     const std::vector<ServerListEntry>& known) {
			for (const ServerListEntry& list : known) {
				if (IsServerListUrl(list.url) && !HasUrl(lists, list.url))
					lists.push_back(list);
			}
			return lists;
		}

		const std::vector<std::string>& BuiltInServerListUrls() {
			static const std::vector<std::string> urls(std::begin(kBuiltInServerLists),
			                                           std::end(kBuiltInServerLists));
			return urls;
		}

		std::vector<ServerListEntry> GetServerLists() {
			return ParseServerLists(cl_zsServerLists.CString());
		}

		std::vector<std::string> GetEnabledServerListUrls() {
			std::vector<std::string> urls;
			for (const ServerListEntry& list : GetServerLists()) {
				if (list.enabled)
					urls.push_back(list.url);
			}
			return urls;
		}

		void SetServerListEnabled(const std::string& url, bool enabled) {
			std::vector<ServerListEntry> lists = GetServerLists();
			for (ServerListEntry& list : lists) {
				if (list.url == url)
					list.enabled = enabled;
			}
			StoreServerLists(lists);
		}

		bool AddServerList(const std::string& url) {
			if (!IsServerListUrl(url))
				return false;
			std::vector<ServerListEntry> lists = GetServerLists();
			if (HasUrl(lists, url)) {
				SetServerListEnabled(url, true);
				return true;
			}
			lists.push_back({url, true});
			StoreServerLists(lists);
			return true;
		}

		void MigrateServerLists(bool importLegacy) {
			// In the order they are to be merged in: the built-in lists first.
			std::vector<ServerListEntry> known;
			for (const std::string& url : BuiltInServerListUrls())
				known.push_back({url, true});
			for (const char* inherited :
			     {cl_serverListUrl.CString(), cl_serverListUrlFallback.CString()}) {
				for (const std::string& url : SplitOnSpaces(inherited))
					known.push_back({url, true});
			}
			if (importLegacy) {
				for (const std::string& url : SplitOnSpaces(LegacySetting(kLegacyOwnListsSetting)))
					known.push_back({url, true});
				// What was excluded comes in turned off, where it was known as
				// well as where it was not: `WithKnownServerLists` takes the
				// first it is given of a URL.
				const std::vector<std::string> excluded =
				  SplitOnSpaces(LegacySetting(kLegacyExcludedListsSetting));
				for (ServerListEntry& list : known) {
					if (std::find(excluded.begin(), excluded.end(), list.url) != excluded.end())
						list.enabled = false;
				}
				for (const std::string& url : excluded)
					known.push_back({url, false});
			}

			const std::vector<ServerListEntry> before = GetServerLists();
			const std::vector<ServerListEntry> after = WithKnownServerLists(before, known);
			for (std::size_t i = before.size(); i < after.size(); i++)
				SPLog("Server lists: %s is new to this configuration, and turned %s",
				      after[i].url.c_str(), after[i].enabled ? "on" : "off");
			StoreServerLists(after);
		}

		void RunVersionMigrations() {
			const ReleaseVersion current = ReleaseVersion::Current();
			const std::string recorded = cl_zsLastVersion.CString();
			// A configuration with no version recorded is one no version that
			// records it has run on: a new one, or one of before this setting.
			const std::optional<ReleaseVersion> last =
			  recorded.empty() ? std::nullopt : ReleaseVersion::Parse(recorded);
			if (last && !(*last < current))
				return;

			SPLog("First run of version %s on this configuration (last: %s)",
			      current.ToString().c_str(), last ? last->ToString().c_str() : "none recorded");
			MigrateServerLists(!last);
			cl_zsLastVersion = current.ToString();
		}

		int CheckServerLists() {
			int failures = 0;
			auto check = [&](bool passed, const char* what) {
				if (!passed) {
					std::printf("FAIL  %s\n", what);
					failures++;
				}
			};
			using Lists = std::vector<ServerListEntry>;
			const std::string a = "https://a.example/serverlist.json";
			const std::string b = "http://b.example/serverlist.json";
			const std::string c = "https://c.example/list";

			// --- what a server list's URL is
			check(IsServerListUrl(a) && IsServerListUrl(b),
			      "http and https URLs are server lists'");
			check(!IsServerListUrl("ftp://a.example/x"), "another scheme is refused");
			check(!IsServerListUrl("https://"), "a URL with no host is refused");
			check(!IsServerListUrl("https:///x"), "a URL with an empty host is refused");
			check(!IsServerListUrl("-" + a), "a URL does not start with the mark of a list off");
			check(!IsServerListUrl("https://a.example/a b"), "a URL holds no space");
			check(!IsServerListUrl(""), "an empty URL is refused");

			// --- the setting, read and written
			check(ParseServerLists("").empty(), "an empty setting holds no list");
			check(ParseServerLists(a + " -" + b) == Lists({{a, true}, {b, false}}),
			      "a list is on, and off with a - before it");
			check(ParseServerLists("  " + a + "   " + b + " ") == Lists({{a, true}, {b, true}}),
			      "spaces around and between lists are not lists");
			check(ParseServerLists(a + " -" + a + " " + a) == Lists({{a, true}}),
			      "a URL given again is dropped, the first kept");
			check(ParseServerLists("nonsense - -- ftp://x/y " + a) == Lists({{a, true}}),
			      "what is no server list's URL is dropped");
			const Lists mixed = {{a, true}, {b, false}, {c, true}};
			check(FormatServerLists(mixed) == a + " -" + b + " " + c, "lists are written in order");
			check(ParseServerLists(FormatServerLists(mixed)) == mixed,
			      "what is written is read back the same");
			check(FormatServerLists({}).empty(), "no list is written as an empty setting");

			// --- a new version's lists
			check(WithKnownServerLists({}, {{a, true}, {b, true}}) == Lists({{a, true}, {b, true}}),
			      "an empty configuration takes every known list, in order");
			check(WithKnownServerLists({{b, false}}, {{a, true}, {b, true}}) ==
			        Lists({{b, false}, {a, true}}),
			      "a list turned off stays off, and a new one is added on");
			check(WithKnownServerLists({{a, true}, {c, true}}, {{a, true}}) ==
			        Lists({{a, true}, {c, true}}),
			      "a list the player added is kept, and nothing is added twice");
			check(WithKnownServerLists({}, {{b, false}, {b, true}}) == Lists({{b, false}}),
			      "of a known list given twice, the first is taken");
			check(WithKnownServerLists({}, {{"gopher://x", true}, {a, true}}) == Lists({{a, true}}),
			      "a known list with no server list's URL is left out");
			const Lists once = WithKnownServerLists({{b, false}}, {{a, true}, {b, true}});
			check(WithKnownServerLists(once, {{a, true}, {b, true}}) == once,
			      "bringing the known lists twice changes nothing more");

			// --- the built-in lists
			const std::vector<std::string>& builtIn = BuiltInServerListUrls();
			check(!builtIn.empty(), "there are built-in lists");
			check(std::all_of(builtIn.begin(), builtIn.end(), IsServerListUrl),
			      "every built-in list has a server list's URL");
			{
				Lists all;
				for (const std::string& url : builtIn)
					all.push_back({url, true});
				check(ParseServerLists(FormatServerLists(all)).size() == builtIn.size(),
				      "no built-in list is given twice");
			}

			// --- the merge
			{
				Json::Reader reader;
				Json::Value first, second;
				reader.parse(R"([{"identifier":"aos://1:2","name":"One","players_current":3,
				                 "players_max":32,"game_version":"0.75"},
				                {"name":"no identifier"}])",
				             first, false);
				reader.parse(R"([{"identifier":" aos://1:2 ","name":"Renamed","players_current":2,
				                 "players_max":64,"game_version":"0.76"},
				                {"identifier":"aos://3:4","name":"Two","players_current":999,
				                 "players_max":-5}])",
				             second, false);
				const Json::Value merged = MergeServerLists({first, second, Json::Value("junk")});
				check(merged.size() == 2,
				      "servers are merged by identifier, those without dropped");
				check(merged[0u]["name"].asString() == "One" &&
				        merged[0u]["game_version"].asString() == "0.75",
				      "the first list to have a server names it");
				check(merged[0u]["players_current"].asInt() == 3 &&
				        merged[0u]["players_max"].asInt() == 64,
				      "the highest player count and limit win");
				check(merged[1u]["players_current"].asInt() == kMaxServerListPlayers &&
				        merged[1u]["players_max"].asInt() == 0,
				      "player counts are kept within what a server can report");
				check(!merged[0u].isMember("sources"), "a merged server says nothing of its lists");
			}
			check(ServerListHost("https://a.example:8080/serverlist.json?x#y") ==
			          "a.example:8080" &&
			        ServerListHost("http://66.135.15.57") == "66.135.15.57",
			      "a list is shown as its host");
			check(ServerListNestingWithin("[[{\"a\":\"[[[[\"}]]", 3),
			      "brackets in a string do not nest");
			check(!ServerListNestingWithin("[[[[1]]]]", 3), "nesting too deep is told");

			std::printf("%s: server lists, %d failed\n", failures ? "FAIL" : "ok", failures);
			return failures;
		}
	} // namespace gui
} // namespace spades
