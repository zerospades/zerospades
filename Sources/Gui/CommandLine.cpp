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

#include "CommandLine.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

#include <Core/Strings.h>
#include <Gui/DocumentTypes.h>

namespace spades {
	namespace {
		/** What an option takes from the arguments after it and does with them:
		 *  an empty string where it was fine, else what was wrong. */
		using Apply = std::function<std::string(CommandLine&, const std::vector<std::string>&)>;

		/**
		 * An option, in the one table the parser and the help are both made
		 * from.
		 */
		struct Option {
			const char* name;
			const char* shortName; // or null
			const char* values;    // as the help names them, or null for none
			int valueCount;
			const char* help; // lines parted by '\n'
			Apply apply;
		};

		bool IsName(const std::string& arg, const char* name) {
			return name && EqualsIgnoringCase(arg, name);
		}

		const std::vector<Option>& Options() {
			static const std::vector<Option> options = {
			  {"--replay", "-r", "FILE", 1, "play back a demo recording",
			   [](CommandLine& c, const std::vector<std::string>& v) {
				   c.replayPath = v[0];
				   return std::string();
			   }},
			  {"--open", nullptr, "FILE", 1,
			   "open a file in its editor, skipping the menus. A file\n"
			   "given on its own does the same, which is what a file\n"
			   "manager passes when it opens one with this program.",
			   [](CommandLine& c, const std::vector<std::string>& v) {
				   const std::string path = LocalPathFromArgument(v[0]);
				   // An editor writes what it opens: handing it a file of
				   // another type is how that file gets something else
				   // written over it.
				   if (!gui::IsEditableDocument(path))
					   return "not a file this program can open: " + path;
				   c.openDocument = path;
				   return std::string();
			   }},
			  {"--try-mod", nullptr, "PATH", 1,
			   "try a mod (folder or .pak) on top of the base game; it\n"
			   "bypasses the startup setup and the enabled-mod set, and\n"
			   "hides the Mods tab, so only this mod applies. A bare\n"
			   "name resolves under the user Mods/ folder.",
			   [](CommandLine& c, const std::vector<std::string>& v) {
				   c.tryMod = v[0];
				   return std::string();
			   }},
			  {"--open-mods", nullptr, nullptr, 0,
			   "open the main menu on its Mods tab, skipping the startup\n"
			   "setup (what the program restarts itself with after the\n"
			   "enabled mods changed)",
			   [](CommandLine& c, const std::vector<std::string>&) {
				   c.openModsTab = true;
				   return std::string();
			   }},
			  {"--register-file-types", nullptr, nullptr, 0,
			   "offer this program for the files its editors open and\n"
			   "for aos:// links, so a file manager can open one with\n"
			   "it and a browser can join a server with it. Windows\n"
			   "only, for the current user; elsewhere this is done\n"
			   "when the program is installed.",
			   [](CommandLine& c, const std::vector<std::string>&) {
				   c.registerFileTypes = true;
				   return std::string();
			   }},
			  {"--unregister-file-types", nullptr, nullptr, 0, "undo --register-file-types",
			   [](CommandLine& c, const std::vector<std::string>&) {
				   c.unregisterFileTypes = true;
				   return std::string();
			   }},
			  {"--help", "-h", nullptr, 0, "show this help",
			   [](CommandLine& c, const std::vector<std::string>&) {
				   c.printHelp = true;
				   return std::string();
			   }},
			  {"--version", "-v", nullptr, 0, "show the version",
			   [](CommandLine& c, const std::vector<std::string>&) {
				   c.printVersion = true;
				   return std::string();
			   }},
			};
			return options;
		}

		const Option* FindOption(const std::string& arg) {
			for (const Option& option : Options()) {
				if (IsName(arg, option.name) || IsName(arg, option.shortName))
					return &option;
			}
			return nullptr;
		}

		// The protocol version a server address is spoken to with, in every
		// spelling that has been accepted around it: `0.75`, `.75`, `75`,
		// each with or without `v=`, and 76 the same ways.
		bool ParseProtocolVersion(const std::string& arg, ProtocolVersion& out) {
			std::string text = arg;
			if (text.size() >= 2 && EqualsIgnoringCase(text.substr(0, 2), "v="))
				text = text.substr(2);
			if (!text.empty() && text[0] == '0')
				text = text.substr(1);
			if (!text.empty() && text[0] == '.')
				text = text.substr(1);
			if (text == "75") {
				out = ProtocolVersion::v075;
				return true;
			}
			if (text == "76") {
				out = ProtocolVersion::v076;
				return true;
			}
			return false;
		}

		void Error(const std::string& message) {
			std::fprintf(stderr, "%s\n(--help lists the options)\n", message.c_str());
		}
	} // namespace

	bool IsServerLink(const std::string& arg) {
		static const std::string scheme = "aos:";
		return arg.size() >= scheme.size() &&
		       EqualsIgnoringCase(arg.substr(0, scheme.size()), scheme);
	}

	std::string ServerAddressFromArgument(const std::string& arg) {
		static const std::string scheme = "aos://";
		// A host name is 253 characters at most; a port and a version add few.
		static const std::size_t kMaxLength = 280;
		if (arg.size() <= scheme.size() || arg.size() > kMaxLength ||
		    !EqualsIgnoringCase(arg.substr(0, scheme.size()), scheme))
			return std::string();

		// A link may end with a slash, which is no part of the address.
		std::string rest = arg.substr(scheme.size());
		while (!rest.empty() && rest.back() == '/')
			rest.pop_back();

		// The host: a name, a dotted address, or the number an Ace of Spades
		// address is.
		std::size_t i = 0;
		while (i < rest.size() &&
		       (std::isalnum((unsigned char)rest[i]) || rest[i] == '.' || rest[i] == '-'))
			i++;
		if (i == 0)
			return std::string();

		// Then a port, a version, or both, in that order, each after a colon.
		auto group = [&rest](std::size_t& at) {
			const std::size_t start = ++at; // past the colon
			while (at < rest.size() && rest[at] != ':')
				at++;
			return rest.substr(start, at - start);
		};
		auto isPort = [](const std::string& text) {
			if (text.empty() || text.size() > 5 ||
			    text.find_first_not_of("0123456789") != std::string::npos)
				return false;
			const int port = std::atoi(text.c_str());
			return port >= 1 && port <= 65535;
		};
		// As an address is ended with one: with its dot (see ServerAddress).
		auto isVersion = [](const std::string& text) {
			return text == "0.75" || text == ".75" || text == "0.76" || text == ".76";
		};
		if (i < rest.size()) {
			if (rest[i] != ':')
				return std::string();
			const std::string first = group(i);
			if (i < rest.size()) {
				const std::string second = group(i);
				if (i < rest.size() || !isPort(first) || !isVersion(second))
					return std::string();
			} else if (!isPort(first) && !isVersion(first)) {
				return std::string();
			}
		}

		// The rest of the program looks for the scheme as it is written here.
		return scheme + rest;
	}

	std::string LocalPathFromArgument(const std::string& arg) {
		static const std::string scheme = "file://";
		if (arg.compare(0, scheme.size(), scheme) != 0)
			return arg;

		// Everything between the scheme and the path is the host, which is empty
		// or "localhost" for a file this machine can open; either way the path
		// starts at the slash that follows it.
		const std::size_t start = arg.find('/', scheme.size());
		if (start == std::string::npos)
			return arg;

		std::string path;
		path.reserve(arg.size() - start);
		for (std::size_t i = start; i < arg.size(); i++) {
			if (arg[i] == '%' && i + 2 < arg.size() && std::isxdigit((unsigned char)arg[i + 1]) &&
			    std::isxdigit((unsigned char)arg[i + 2])) {
				path += char(std::strtol(arg.substr(i + 1, 2).c_str(), nullptr, 16));
				i += 2;
			} else {
				path += arg[i];
			}
		}

		// A Windows URL names a drive after the leading slash (`file:///C:/a.kv6`),
		// and the slash is not part of the path it stands for.
		if (path.size() >= 3 && path[0] == '/' && path[2] == ':')
			path.erase(0, 1);

		return path;
	}

	CommandLineResult ParseCommandLine(int argc, char** argv, CommandLine& out) {
		std::vector<std::string> args;
		for (int i = 1; i < argc; i++)
			args.push_back(argv[i] ? argv[i] : "");

		bool versionGiven = false;
		bool optionsEnded = false;   // a bare `--`: only files and addresses follow
		std::string skippedOption;   // an unknown option just skipped, for its value
		for (std::size_t i = 0; i < args.size(); i++) {
			const std::string& arg = args[i];
			const std::string skippedBefore = skippedOption;
			skippedOption.clear();
			if (arg.empty())
				continue;

			if (arg[0] != '-' || optionsEnded) {
				// What is not an option: a server address, its protocol
				// version, or a file to open.
				if (IsServerLink(arg)) {
					out.serverAddress = ServerAddressFromArgument(arg);
					if (out.serverAddress.empty()) {
						Error("Not a server address: " + arg);
						return CommandLineResult::Error;
					}
				} else if (ParseProtocolVersion(arg, out.protocolVersion)) {
					versionGiven = true;
				} else {
					// A bare file is how a file manager hands one over: "open
					// with" passes the file and nothing else, as a path or as a
					// `file://` URL.
					const std::string path = LocalPathFromArgument(arg);
					if (!gui::IsEditableDocument(path)) {
						// An option skipped as not ours may have brought a value
						// of its own, not ours either.
						if (!skippedBefore.empty()) {
							std::fprintf(stderr,
							             "Ignoring what may be the value of %s: %s\n",
							             skippedBefore.c_str(), arg.c_str());
							continue;
						}
						Error("Not an option, a server address or a file this program can open: " +
						      arg);
						return CommandLineResult::Error;
					}
					out.openDocument = path;
				}
				continue;
			}

			if (arg == "--") {
				// The options end here, as they do everywhere: what follows is
				// a file or an address, whatever it starts with.
				optionsEnded = true;
				continue;
			}

			const Option* option = FindOption(arg);
			if (!option) {
				// macOS hands a program launched from the Finder a process
				// serial number of its own; it is not the user's.
				if (arg.compare(0, 5, "-psn_") != 0) {
					std::fprintf(stderr, "Ignoring an option this program does not know: %s\n",
					             arg.c_str());
					skippedOption = arg;
				}
				continue;
			}

			// Its values are the arguments right after it, all of them there.
			if (i + std::size_t(option->valueCount) >= args.size()) {
				Error(std::string(option->name) + " takes " + option->values);
				return CommandLineResult::Error;
			}
			const std::vector<std::string> values(args.begin() + std::ptrdiff_t(i) + 1,
			                                      args.begin() + std::ptrdiff_t(i) + 1 +
			                                        option->valueCount);
			i += std::size_t(option->valueCount);
			const std::string problem = option->apply(out, values);
			if (!problem.empty()) {
				Error(problem);
				return CommandLineResult::Error;
			}
		}

		// --- What was given has to hang together
		int starts = 0;
		starts += out.serverAddress.empty() ? 0 : 1;
		starts += out.replayPath.empty() ? 0 : 1;
		starts += out.openDocument.empty() ? 0 : 1;
		if (starts > 1) {
			Error("Give one thing to start at most: a server address, --replay or a file to "
			      "open");
			return CommandLineResult::Error;
		}
		if (versionGiven && out.serverAddress.empty()) {
			Error("A protocol version is for the server address it comes with, and none was "
			      "given");
			return CommandLineResult::Error;
		}
		if (out.registerFileTypes && out.unregisterFileTypes) {
			Error("--register-file-types and --unregister-file-types undo each other");
			return CommandLineResult::Error;
		}
		return CommandLineResult::Run;
	}

	void PrintCommandLineHelp(const char* program) {
		// The program's own name, not the path it was started by.
		std::string name = program && *program ? program : "ZeroSpades";
		const std::size_t slash = name.find_last_of("/\\");
		if (slash != std::string::npos)
			name = name.substr(slash + 1);

		const int kColumn = 24; // where an option's help starts
		auto print = [&](const Option& option) {
			std::string head = std::string("  ") + option.name;
			if (option.shortName)
				head += std::string(", ") + option.shortName;
			if (option.values)
				head += std::string(" ") + option.values;
			std::printf("%s", head.c_str());
			int column = int(head.size());
			if (column + 1 > kColumn) {
				std::printf("\n");
				column = 0;
			}
			const std::string help = option.help;
			std::size_t start = 0;
			while (true) {
				const std::size_t end = help.find('\n', start);
				std::printf("%*s%s\n", kColumn - column, "",
				            help.substr(start, end - start).c_str());
				column = 0;
				if (end == std::string::npos)
					break;
				start = end + 1;
			}
		};

		std::printf("usage: %s [OPTIONS...] [aos://ADDRESS [v=0.75|v=0.76]] [FILE]\n",
		            name.c_str());
		std::printf("  aos://ADDRESS         connect to that server; v=0.75 (the default)\n");
		std::printf("                        or v=0.76 says its protocol version\n");
		std::printf("  FILE                  a file to open in its editor, as --open\n");
		std::printf("  --                    the options end here: what follows is a file\n");
		std::printf("                        or an address, whatever it starts with\n");
		for (const Option& option : Options())
			print(option);
		std::printf("\nAuto-recording can be enabled with the cg_demoAutoRecord setting.\n");
		std::printf("Recordings are kept in the Demos/ folder; only the last 10 are retained.\n");
	}
} // namespace spades
