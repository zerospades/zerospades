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
 along with OpenSpades.  If not, see <http://www.gnu.org/licenses/>.

 */

#pragma once

#include <string>

namespace spades {
	class ServerAddress;

	/** The path to the user resource directory. Can be empty. */
	extern std::string g_userResourceDirectory;

	/** argv[0] captured at startup, used to relaunch the program. */
	extern std::string g_executablePath;

	/** Set by --open-mods. Skips the startup window and selects the Mods tab. */
	extern bool g_openModsTab;

	/** Set by --try-mod. Mounts one mod in isolation, bypasses the startup
	 * window and the enabled-mod set, and hides the Mods tab. */
	extern bool g_tryMod;

	/** A file to open in its editor at startup, from the command line, from
	 * a file manager's "Open with", or from a file dropped on the splash window.
	 * Empty when the program was started without one. Cleared once opened. */
	extern std::string g_openDocumentPath;

	/** A server to connect to at startup (`aos://...`), from the command line,
	 * which is also how Windows and Linux hand over a link opened in a browser,
	 * or from the link macOS sends to the process it has just started or to its
	 * setup window. Empty when there is none. */
	extern std::string g_openServerAddress;

	void StartClient(const ServerAddress&);
	/** Runs the main screen. A model path opens it straight in the editor, which
	 * is how a file given on the command line or by the desktop gets there. A
	 * server address is joined from the menus, which leaving it comes back to. */
	void StartMainScreen(const std::string& openDocumentPath = std::string(),
	                     const std::string& serverAddress = std::string());
	void StartDemoReplay(const std::string& demoPath);

	/** Relaunch the program with --open-mods, then exit the current process. */
	void RelaunchForMods();
} // namespace spades
