/*
 Copyright (c) 2026 Francois ND
 based on code of OpenSpades (c) yvt 2013.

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

#include <cstdint>
#include <string>
#include <vector>

#include "PieMenu.h"

// The chat commands a server says it accepts, in the shape the *Command Completion*
// protocol extension (extension id 0x38, packet id 0x78) puts on the wire. They only
// guide the player: nothing here ever stops a line from being sent.

namespace spades {
	namespace client {

		enum class CommandParamType : std::uint8_t {
			Text = 0,
			Player = 1,
			Choice = 2,
			Block = 3,
			Point = 4,
			Ray = 5,
		};

		/** The aim token that fills a param of this type, or null when it has none. */
		const char* AimToken(CommandParamType);
		/** How many space-separated arguments a param of this type takes. */
		int ArgumentCount(CommandParamType);

		struct CommandParam {
			/** A reserved type is read as `Text`. */
			CommandParamType type = CommandParamType::Text;
			/** The command runs without it. */
			bool optional = false;
			/** Masked while typed and kept out of the history. So is an optional
			 * param right before a secret one, which may be typed in its place. */
			bool secret = false;
			/** What a hint calls it. */
			std::string name;
			/** Only for `Choice`. */
			std::vector<std::string> choices;

			/** As a hint shows it: `<name>`, or `[name]` when optional. */
			std::string Label() const;
		};

		struct ServerCommand {
			/** Without the `/`. Every name works alike; the first one is listed. */
			std::vector<std::string> names;
			std::string help;
			std::vector<CommandParam> params;

			/** The params as a hint: `<player> [reason]`. */
			std::string Usage() const;
		};

		/** Whether two command names match: ASCII case is ignored and nothing else. */
		bool CommandNamesMatch(const std::string& a, const std::string& b);
		/** Whether `name` starts with `prefix`, by the same rule. */
		bool CommandNameHasPrefix(const std::string& name, const std::string& prefix);

		class CommandList {
			std::vector<ServerCommand> commands;

		public:
			bool IsEmpty() const { return commands.empty(); }
			const std::vector<ServerCommand>& GetCommands() const { return commands; }

			/** The command that has this name, or null. */
			const ServerCommand* Find(const std::string& name) const;

			/** Adds a command, in the place of every command it shares a name with: it
			 * stands where the first of them stood. */
			void Add(ServerCommand);
			/** Removes the command that has this name, if any. */
			void Remove(const std::string& name);
			void Clear() { commands.clear(); }
		};

		/**
		 * Reads a Commands sub packet, from just after its sub packet id to the end
		 * of the packet. It is applied whole or not at all: a malformed one gives
		 * nothing and `error` says why.
		 */
		stmp::optional<std::vector<ServerCommand>> ParseCommands(const std::string& data,
																 std::string& error);

		/** Reads the names of a Remove sub packet, the same way. */
		stmp::optional<std::vector<std::string>> ParseCommandNames(const std::string& data,
																   std::string& error);

		/** Where the end of a typed line stands among a command's params. */
		struct CommandLineCursor {
			/** The listed command the line starts with, or null. */
			const ServerCommand* command = nullptr;
			/** The param the last word belongs to, or null past the last one. */
			const CommandParam* param = nullptr;
			/** Byte index at which the last word starts. */
			size_t wordStart = 0;
			/** The last word as typed so far; empty after a space. */
			std::string word;
			/** Byte index of the first word given to a secret param, typed yet or
			 * not, or `-1`. */
			int secretStart = -1;
		};

		/** Reads `text`, a whole chat line, up to its end. */
		CommandLineCursor LocateCommandArgument(const CommandList&, const std::string& text);

		/** An argument the client inserts: in double quotes when it holds whitespace. */
		std::string QuoteCommandArgument(const std::string&);

		struct ExpandedCommandLine {
			std::string line;
			/** A token that stands for nothing because nothing is aimed at. When it
			 * is not empty, the line was not expanded and must not be sent. */
			std::string emptyToken;
		};

		/**
		 * Replaces the aim tokens of a line: `%p`, `%b`, `%h` and `%r`, each only as
		 * a whole word outside double quotes, in a line whose first word is a listed
		 * command's name. Any other line comes out as it went in.
		 */
		ExpandedCommandLine ExpandCommandLine(const CommandList&, const std::string& line,
											  const PieAim&);
	} // namespace client
} // namespace spades
