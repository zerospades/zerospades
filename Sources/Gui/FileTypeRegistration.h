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

namespace spades {
	/**
	 * Tells the desktop that this program opens the document types an editor
	 * can open (see DocumentTypes), so a file manager offers it for them, and
	 * `aos://` links, so a browser can join a server with it.
	 *
	 * Only Windows needs this at runtime: there, an association is a registry
	 * entry a program makes for itself. A package installs the equivalent on
	 * Linux (a MIME definition and a desktop entry) and a bundle carries it on
	 * macOS (the document types and the link scheme in its Info.plist), so both
	 * report that there is nothing to do.
	 *
	 * The registration is per-user and additive: it adds this program to the
	 * list of programs offered for a file or a link without taking either from
	 * whatever already holds it, so it needs no administrator and displaces
	 * nothing. A link, or a double click on a file, opens with this program
	 * outright only where no other program opens it; elsewhere the user picks
	 * it in the system's settings.
	 * `Unregister` removes what `Register` wrote, and the keys it made for
	 * it where nothing else is in them.
	 *
	 * Both return an empty string on success, or a message saying what failed.
	 * `opensLinks`, when given, is told whether a link now opens with this
	 * program.
	 */
	std::string RegisterFileTypes(bool* opensLinks = nullptr);
	std::string UnregisterFileTypes();

	/**
	 * Whether registering is this program's to do (Windows), which is where a
	 * screen has something to offer for it.
	 */
	bool RegistersFileTypesItself();

	/**
	 * `RegisterFileTypes` and `UnregisterFileTypes` for a screen: each does it
	 * and returns what to tell the user, translated, whichever way it went.
	 */
	std::string RegisterFileTypesAndReport();
	std::string UnregisterFileTypesAndReport();

	/**
	 * Whether there is a registration to offer the user: the system leaves it
	 * to the program (Windows), and a complete one is not in place for the
	 * program where it is now.
	 */
	bool CanOfferFileTypeRegistration();
} // namespace spades
