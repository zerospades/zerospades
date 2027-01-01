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

#include "FileTypeRegistration.h"

#include <Core/Debug.h>
#include <Core/Strings.h>

#ifdef _WIN32
#include <Gui/DocumentTypes.h>
#include <windows.h>
// After windows.h, which it expects to be included first.
#include <shlobj.h>

#include <vector>
#endif

namespace spades {
#ifdef _WIN32
	namespace {
		std::wstring Widen(const std::string& s) {
			if (s.empty())
				return std::wstring();
			int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
			if (n <= 0)
				return std::wstring();
			std::wstring w(size_t(n), L'\0');
			MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
			return w;
		}

		std::string ErrorMessage(const char* what, LSTATUS status) {
			return std::string(what) + " failed (error " + std::to_string(long(status)) + ")";
		}

		/** The key under the user's classes that `type` is registered under. One
		 *  program identifier per file type, named after the program so it cannot
		 *  collide with another's: "ZeroSpades.kv6". */
		std::wstring ProgIdOf(const gui::DocumentType& type) {
			return L"ZeroSpades" + Widen(type.extension);
		}

		/** The absolute path of the running executable, which is what the desktop
		 *  has to be told to run. */
		std::wstring ExecutablePath() {
			std::vector<wchar_t> buf(32768);
			DWORD n = GetModuleFileNameW(nullptr, buf.data(), DWORD(buf.size()));
			if (n == 0 || n >= buf.size())
				return std::wstring();
			return std::wstring(buf.data(), n);
		}

		LSTATUS WriteString(HKEY root, const std::wstring& subKey, const wchar_t* valueName,
		                    const std::wstring& value) {
			HKEY key = nullptr;
			LSTATUS status = RegCreateKeyExW(root, subKey.c_str(), 0, nullptr,
			                                 REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &key,
			                                 nullptr);
			if (status != ERROR_SUCCESS)
				return status;

			status = RegSetValueExW(key, valueName, 0, REG_SZ,
			                        reinterpret_cast<const BYTE*>(value.c_str()),
			                        DWORD((value.size() + 1) * sizeof(wchar_t)));
			RegCloseKey(key);
			return status;
		}

		/** The string `valueName` holds under `subKey` (its default value when
		 *  null), or an empty one where there is none. */
		std::wstring ReadString(HKEY root, const std::wstring& subKey, const wchar_t* valueName) {
			wchar_t buf[512];
			DWORD size = sizeof(buf);
			if (RegGetValueW(root, subKey.c_str(), valueName,
			                 RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, buf,
			                 &size) != ERROR_SUCCESS)
				return std::wstring();
			return std::wstring(buf);
		}

		/** Removes `subKey` if nothing is left in it, neither a key nor a value. */
		void DeleteKeyIfEmpty(const std::wstring& subKey) {
			HKEY key = nullptr;
			if (RegOpenKeyExW(HKEY_CURRENT_USER, subKey.c_str(), 0, KEY_READ, &key) !=
			    ERROR_SUCCESS)
				return;
			DWORD subKeys = 0, values = 0;
			LSTATUS status = RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &subKeys, nullptr,
			                                  nullptr, &values, nullptr, nullptr, nullptr, nullptr);
			RegCloseKey(key);
			if (status == ERROR_SUCCESS && subKeys == 0 && values == 0)
				RegDeleteKeyW(HKEY_CURRENT_USER, subKey.c_str());
		}

		/** Whether a program other than `progId` is offered for `extension`,
		 *  for this user or for the machine. */
		bool OtherProgramOffered(const std::wstring& extension, const std::wstring& progId) {
			HKEY key = nullptr;
			if (RegOpenKeyExW(HKEY_CLASSES_ROOT, (extension + L"\\OpenWithProgids").c_str(), 0,
			                  KEY_READ, &key) != ERROR_SUCCESS)
				return false;
			bool other = false;
			for (DWORD index = 0; !other; index++) {
				wchar_t name[256];
				DWORD length = DWORD(sizeof(name) / sizeof(name[0]));
				if (RegEnumValueW(key, index, name, &length, nullptr, nullptr, nullptr,
				                  nullptr) != ERROR_SUCCESS)
					break;
				other = progId != name;
			}
			RegCloseKey(key);
			return other;
		}
	} // namespace

	namespace {
		std::string RegisterFileType(const gui::DocumentType& type, const std::wstring& exe) {
			const std::wstring extension = Widen(type.extension);
			const std::wstring progId = ProgIdOf(type);
			const std::wstring progIdKey = L"Software\\Classes\\" + progId;

			// What the type is called, what it looks like, and what opens it. The
			// quotes around the path and the argument are what keeps a program or
			// a file in a folder with a space in its name working.
			LSTATUS status =
			  WriteString(HKEY_CURRENT_USER, progIdKey, nullptr, Widen(type.description));
			if (status != ERROR_SUCCESS)
				return ErrorMessage("Writing the file type", status);

			status =
			  WriteString(HKEY_CURRENT_USER, progIdKey + L"\\DefaultIcon", nullptr, exe + L",0");
			if (status != ERROR_SUCCESS)
				return ErrorMessage("Writing the file type icon", status);

			status = WriteString(HKEY_CURRENT_USER, progIdKey + L"\\shell\\open\\command",
			                     nullptr, L"\"" + exe + L"\" \"%1\"");
			if (status != ERROR_SUCCESS)
				return ErrorMessage("Writing the open command", status);

			// Offered for the extension: this program joins the "Open with"
			// list, and whatever opens these files today keeps doing so.
			status = WriteString(HKEY_CURRENT_USER,
			                     L"Software\\Classes\\" + extension + L"\\OpenWithProgids",
			                     progId.c_str(), std::wstring());
			if (status != ERROR_SUCCESS)
				return ErrorMessage("Adding the program to the file type", status);

			// And what a double click opens, only where no program is, neither
			// as what opens the type nor offered for it: a type nothing opens
			// has nothing to lose, and the file opens without a question. Where
			// this program already was, it stays.
			const std::wstring holder = ReadString(HKEY_CLASSES_ROOT, extension, nullptr);
			if (holder == progId || (holder.empty() && !OtherProgramOffered(extension, progId))) {
				status = WriteString(HKEY_CURRENT_USER, L"Software\\Classes\\" + extension, nullptr,
				                     progId);
				if (status != ERROR_SUCCESS)
					return ErrorMessage("Writing what opens the file type", status);
			}
			return std::string();
		}

		std::string UnregisterFileType(const gui::DocumentType& type) {
			const std::wstring extension = Widen(type.extension);
			const std::wstring progId = ProgIdOf(type);
			const std::wstring progIdKey = L"Software\\Classes\\" + progId;

			// Deleting the tree under the program's own identifier takes the
			// command and the icon with it. A key that is already gone is not a
			// failure: the point is that it ends up absent.
			LSTATUS status = RegDeleteTreeW(HKEY_CURRENT_USER, progIdKey.c_str());
			if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND)
				return ErrorMessage("Removing the file type", status);

			// What a double click opens, where that is this program: the
			// extension's default value, which a null name stands for.
			const std::wstring extensionKey = L"Software\\Classes\\" + extension;
			HKEY key = nullptr;
			if (ReadString(HKEY_CURRENT_USER, extensionKey, nullptr) == progId &&
			    RegOpenKeyExW(HKEY_CURRENT_USER, extensionKey.c_str(), 0, KEY_SET_VALUE, &key) ==
			      ERROR_SUCCESS) {
				RegDeleteValueW(key, nullptr);
				RegCloseKey(key);
			}

			key = nullptr;
			status = RegOpenKeyExW(
			  HKEY_CURRENT_USER,
			  (L"Software\\Classes\\" + extension + L"\\OpenWithProgids").c_str(), 0,
			  KEY_SET_VALUE, &key);
			if (status == ERROR_SUCCESS) {
				RegDeleteValueW(key, progId.c_str());
				RegCloseKey(key);
			} else if (status != ERROR_FILE_NOT_FOUND) {
				return ErrorMessage("Removing the program from the file type", status);
			}

			// The keys made for the two, where they were all that was in them.
			DeleteKeyIfEmpty(extensionKey + L"\\OpenWithProgids");
			DeleteKeyIfEmpty(extensionKey);
			return std::string();
		}
	} // namespace

	// --- `aos://` links, which a browser hands to whatever the desktop says
	// opens them.
	namespace {
		const wchar_t* const kLinkScheme = L"aos";
		const wchar_t* const kLinkDescription = L"URL:Ace of Spades server";
		const wchar_t* const kLinkProgId = L"ZeroSpades.aos";
		const wchar_t* const kLinkProgIdKey = L"Software\\Classes\\ZeroSpades.aos";
		const wchar_t* const kLinkSchemeKey = L"Software\\Classes\\aos";
		const wchar_t* const kApplicationKey = L"Software\\ZeroSpades";
		const wchar_t* const kCapabilitiesKey = L"Software\\ZeroSpades\\Capabilities";
		const wchar_t* const kRegisteredApplicationsKey = L"Software\\RegisteredApplications";
		const wchar_t* const kApplicationName = L"ZeroSpades";
		/** Says, in the scheme's own key, that this program wrote it. */
		const wchar_t* const kOwnerValue = L"RegisteredBy";

		/** Whether the user's `aos` key is one this program wrote. */
		bool OwnsLinkScheme() {
			wchar_t buf[64];
			DWORD size = sizeof(buf);
			LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, kLinkSchemeKey, kOwnerValue,
			                              RRF_RT_REG_SZ, nullptr, buf, &size);
			return status == ERROR_SUCCESS && std::wstring(buf) == kApplicationName;
		}

		/** Whether the user picked, in the system's settings, another program
		 *  for the scheme than this one: that choice is what opens a link. */
		bool UserChoseAnotherForLinks() {
			const std::wstring choice =
			  ReadString(HKEY_CURRENT_USER,
			             L"Software\\Microsoft\\Windows\\Shell\\Associations\\UrlAssociations\\"
			             L"aos\\UserChoice",
			             L"ProgId");
			if (choice.empty() || choice == kLinkProgId)
				return false;
			// The scheme's own key, picked by its name, is this program where
			// the key is.
			return !(choice == kLinkScheme && OwnsLinkScheme());
		}

		/** Whether anything, for this user or for the machine, opens the scheme. */
		bool LinkSchemeIsTaken() {
			HKEY key = nullptr;
			if (RegOpenKeyExW(HKEY_CLASSES_ROOT, kLinkScheme, 0, KEY_READ, &key) != ERROR_SUCCESS)
				return false;
			RegCloseKey(key);
			return true;
		}

		// The link comes from a web page: after `--` it is an address or
		// nothing, whatever it was made to look like.
		std::wstring LinkCommand(const std::wstring& exe) {
			return L"\"" + exe + L"\" -- \"%1\"";
		}

		/** What opens a link, under `key`: the description that makes the key a
		 *  link scheme, the icon, and the command. */
		LSTATUS WriteLinkHandler(const std::wstring& key, const std::wstring& exe) {
			LSTATUS status = WriteString(HKEY_CURRENT_USER, key, nullptr, kLinkDescription);
			if (status != ERROR_SUCCESS)
				return status;
			// Its presence is what tells a browser the key stands for a scheme.
			status = WriteString(HKEY_CURRENT_USER, key, L"URL Protocol", std::wstring());
			if (status != ERROR_SUCCESS)
				return status;
			status = WriteString(HKEY_CURRENT_USER, key + L"\\DefaultIcon", nullptr, exe + L",0");
			if (status != ERROR_SUCCESS)
				return status;
			return WriteString(HKEY_CURRENT_USER, key + L"\\shell\\open\\command", nullptr,
			                   LinkCommand(exe));
		}

		/** Whether `value` is under `subKey`, whatever it holds. */
		bool HasValue(const wchar_t* subKey, const wchar_t* value) {
			return RegGetValueW(HKEY_CURRENT_USER, subKey, value, RRF_RT_ANY, nullptr, nullptr,
			                    nullptr) == ERROR_SUCCESS;
		}

		/** Registers the program for links. `opensLinks` says whether a link now
		 *  opens with it, which it does not where another program has the
		 *  scheme. */
		std::string RegisterLinkScheme(const std::wstring& exe, bool& opensLinks) {
			opensLinks = false;

			// Offered for the scheme, as for a file type: the program is listed
			// among those that can open it, where the user picks one (Settings,
			// Default apps), and takes it from nobody.
			LSTATUS status = WriteLinkHandler(kLinkProgIdKey, exe);
			if (status != ERROR_SUCCESS)
				return ErrorMessage("Writing the link type", status);

			status =
			  WriteString(HKEY_CURRENT_USER, kCapabilitiesKey, L"ApplicationName", kApplicationName);
			if (status == ERROR_SUCCESS)
				status = WriteString(HKEY_CURRENT_USER, kCapabilitiesKey, L"ApplicationDescription",
				                     L"A client for Ace of Spades servers");
			if (status == ERROR_SUCCESS)
				status =
				  WriteString(HKEY_CURRENT_USER, std::wstring(kCapabilitiesKey) + L"\\URLAssociations",
				              kLinkScheme, kLinkProgId);
			if (status != ERROR_SUCCESS)
				return ErrorMessage("Adding the program to the link type", status);

			// The scheme itself, which is what opens a link when the user has
			// picked nothing: only where no program has it, or where this one
			// already wrote it (and may have moved since). The mark that says it
			// is ours goes in first, so a key left half written by a failure is
			// still one the next registration repairs and an unregistration
			// removes.
			if (!LinkSchemeIsTaken() || OwnsLinkScheme()) {
				status =
				  WriteString(HKEY_CURRENT_USER, kLinkSchemeKey, kOwnerValue, kApplicationName);
				if (status == ERROR_SUCCESS)
					status = WriteLinkHandler(kLinkSchemeKey, exe);
				if (status != ERROR_SUCCESS)
					return ErrorMessage("Writing the link scheme", status);
				opensLinks = !UserChoseAnotherForLinks();
			}

			// Last, as what says the registration went through to its end (see
			// CanOfferFileTypeRegistration): the entry that lists the program
			// among those the user can pick.
			status = WriteString(HKEY_CURRENT_USER, kRegisteredApplicationsKey, kApplicationName,
			                     kCapabilitiesKey);
			if (status != ERROR_SUCCESS)
				return ErrorMessage("Listing the program for the link type", status);
			return std::string();
		}

		std::string UnregisterLinkScheme() {
			// Every step is tried, whatever the one before it did: what can be
			// removed is, and the first failure is the one reported.
			std::string firstError;
			auto failed = [&firstError](const char* what, LSTATUS status) {
				if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND && firstError.empty())
					firstError = ErrorMessage(what, status);
			};

			// The entry that says the registration is complete goes first, so
			// one that is half removed does not pass for one in place.
			HKEY key = nullptr;
			LSTATUS status =
			  RegOpenKeyExW(HKEY_CURRENT_USER, kRegisteredApplicationsKey, 0, KEY_SET_VALUE, &key);
			if (status == ERROR_SUCCESS) {
				failed("Removing the program from the registered ones",
				       RegDeleteValueW(key, kApplicationName));
				RegCloseKey(key);
			} else {
				failed("Removing the program from the registered ones", status);
			}

			// The scheme's key only where the mark in it says it is ours.
			if (OwnsLinkScheme())
				failed("Removing the link scheme",
				       RegDeleteTreeW(HKEY_CURRENT_USER, kLinkSchemeKey));

			failed("Removing the link type", RegDeleteTreeW(HKEY_CURRENT_USER, kLinkProgIdKey));
			failed("Removing the program from the link type",
			       RegDeleteTreeW(HKEY_CURRENT_USER, kCapabilitiesKey));
			// The key the capabilities were in, if they were all it held.
			DeleteKeyIfEmpty(kApplicationKey);
			return firstError;
		}
	} // namespace

	bool RegistersFileTypesItself() { return true; }

	bool CanOfferFileTypeRegistration() {
		const std::wstring exe = ExecutablePath();
		if (exe.empty())
			return false;

		// Nothing to offer where a registration went through to its end (the
		// entry it writes last is there) for the program where it is now (the
		// command of its link type names the executable).
		if (!HasValue(kRegisteredApplicationsKey, kApplicationName))
			return true;
		std::vector<wchar_t> buf(32768);
		DWORD size = DWORD(buf.size() * sizeof(wchar_t));
		LSTATUS status = RegGetValueW(
		  HKEY_CURRENT_USER, (std::wstring(kLinkProgIdKey) + L"\\shell\\open\\command").c_str(),
		  nullptr, RRF_RT_REG_SZ, nullptr, buf.data(), &size);
		// Without case, as paths are: the same program started another way may
		// be spelled another way.
		return !(status == ERROR_SUCCESS &&
		         CompareStringOrdinal(buf.data(), -1, LinkCommand(exe).c_str(), -1, TRUE) ==
		           CSTR_EQUAL);
	}

	std::string RegisterFileTypes(bool* opensLinks) {
		if (opensLinks)
			*opensLinks = false;
		const std::wstring exe = ExecutablePath();
		if (exe.empty())
			return "Could not determine where this program is installed";

		// Only what an editor can open: offering the program for a file it
		// would refuse helps nobody.
		bool any = false;
		std::string error;
		for (const gui::DocumentType& type : gui::DocumentTypes()) {
			if (!type.editable || !error.empty())
				continue;
			any = true;
			error = RegisterFileType(type, exe);
		}
		if (!any)
			return "No file type to register";

		bool links = false;
		if (error.empty())
			error = RegisterLinkScheme(exe, links);
		if (opensLinks)
			*opensLinks = error.empty() && links;

		// Shell caches associations; without this the change shows up only after
		// a sign-out. Also for what was written before a failure.
		SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
		return error;
	}

	std::string UnregisterFileTypes() {
		// Every listed type, editable or not: whatever an earlier version
		// registered is taken back, and a type that was never registered has
		// nothing to remove.
		std::string firstError;
		for (const gui::DocumentType& type : gui::DocumentTypes()) {
			std::string error = UnregisterFileType(type);
			if (firstError.empty())
				firstError = error;
		}
		std::string error = UnregisterLinkScheme();
		if (firstError.empty())
			firstError = error;
		SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
		return firstError;
	}
#else
	namespace {
		// Linux packages install a MIME definition and a desktop entry; a macOS
		// bundle carries its document types and its link scheme in its
		// Info.plist. Neither is a thing the running program writes for itself.
		const char* const kNotOurJob = "This system registers file types and links when the "
		                               "program is installed, not from the program itself";
	} // namespace

	bool RegistersFileTypesItself() { return false; }

	bool CanOfferFileTypeRegistration() { return false; }

	std::string RegisterFileTypes(bool* opensLinks) {
		if (opensLinks)
			*opensLinks = false;
		return kNotOurJob;
	}

	std::string UnregisterFileTypes() { return kNotOurJob; }
#endif

	std::string RegisterFileTypesAndReport() {
		bool opensLinks = false;
		const std::string error = RegisterFileTypes(&opensLinks);
		if (!error.empty()) {
			SPLog("[!] Registering file types and links failed: %s", error.c_str());
			return _Tr("FileTypes", "Setting this up failed:\n\n{0}", error);
		}
		SPLog("File types and links registered");
		if (opensLinks)
			return _Tr("FileTypes", "Done: aos:// links now open with ZeroSpades.");
		return _Tr("FileTypes",
		           "Another program opens aos:// links on this computer, and still does.\n\n"
		           "To use ZeroSpades for them, pick it for the AOS link type in the system "
		           "settings, under default apps.");
	}

	std::string UnregisterFileTypesAndReport() {
		const std::string error = UnregisterFileTypes();
		if (!error.empty()) {
			SPLog("[!] Unregistering file types and links failed: %s", error.c_str());
			return _Tr("FileTypes", "Removing this failed:\n\n{0}", error);
		}
		SPLog("File types and links unregistered");
		return _Tr("FileTypes",
		           "Done: ZeroSpades no longer opens aos:// links or voxel model files.");
	}
} // namespace spades
