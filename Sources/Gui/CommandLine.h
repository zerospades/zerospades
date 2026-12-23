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

#pragma once

#include <string>
#include <vector>

#include <Core/ServerAddress.h>

namespace spades {
	/**
	 * What the program was asked to do on its command line, parsed once by
	 * ParseCommandLine and read from here by whoever acts on it.
	 */
	struct CommandLine {
		// --- What to start: one of these at most (the main screen otherwise)
		/** A server to connect to (`aos://...`), with its protocol version. */
		std::string serverAddress;
		ProtocolVersion protocolVersion = ProtocolVersion::v075;
		/** A demo to play back (--replay). */
		std::string replayPath;
		/** A file to open in its editor (--open, or the file on its own). */
		std::string openDocument;

		// --- How to start it
		/** A mod to try on its own (--try-mod). */
		std::string tryMod;
		/** Open the main screen on its Mods tab (--open-mods). */
		bool openModsTab = false;

		// --- Something else than the game, done and over with
		bool printHelp = false;
		bool printVersion = false;
		bool registerFileTypes = false;
		bool unregisterFileTypes = false;
	};

	/** What ParseCommandLine found. */
	enum class CommandLineResult {
		Run,  // parsed; go on
		Error // a usage error, already reported on stderr: exit with code 2
	};

	/**
	 * Parses `argv` into `out`.
	 *
	 * A usage error -- an option missing its value, a value that is not one,
	 * options that contradict each other -- is reported on stderr and makes
	 * the result Error. An option that is not known is warned about and
	 * skipped, along with the value it may have brought, as a system may add
	 * options of its own when it starts a program. A bare `--` ends the
	 * options, as it does everywhere.
	 */
	CommandLineResult ParseCommandLine(int argc, char** argv, CommandLine& out);

	/** Prints the options. `program` is how the program was started. */
	void PrintCommandLineHelp(const char* program);

	/**
	 * Whether `arg` is a link of the scheme the desktop hands this program
	 * (`aos:`, in any case), well formed or not. Such a thing is a server
	 * address or nothing: it is never taken for a file, whatever it ends with.
	 */
	bool IsServerLink(const std::string& arg);

	/**
	 * The server address in what a desktop hands over for an `aos://` link, as
	 * a browser passes the link it was asked to open: the scheme in lower case
	 * whatever case it came in, and without the slash a link may end with.
	 *
	 * A link comes from a web page, so only what an address is made of gets
	 * through: a host name, a dotted address or a number, then a port (1 to
	 * 65535), a protocol version (`:0.75`, `:0.76`), or a port and a version in
	 * that order. Empty for anything else.
	 */
	std::string ServerAddressFromArgument(const std::string& arg);

	/**
	 * A local path from what a desktop hands over: a `file://` URL as a file
	 * manager passes one (percent-encoded), or a path, returned unchanged.
	 */
	std::string LocalPathFromArgument(const std::string& arg);
} // namespace spades
