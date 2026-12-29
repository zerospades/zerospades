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

#include "CommandCompletion.h"

#include <algorithm>

#include <Core/CP437.h>
#include <Core/Strings.h>

namespace spades {
	namespace client {

		namespace {
			constexpr std::uint8_t kParamFlagOptional = 1 << 0;
			constexpr std::uint8_t kParamFlagSecret = 1 << 1;

			char LowerASCII(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

			bool IsSpace(char c) {
				return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
			}

			/** Walks a packet, failing rather than reading past its end. */
			class Reader {
				const std::string& data;
				size_t pos = 0;

			public:
				std::string error;

				explicit Reader(const std::string& d) : data(d) {}

				bool AtEnd() const { return pos == data.size(); }

				bool Byte(std::uint8_t& out) {
					if (pos >= data.size()) {
						error = "a record runs past the end of the packet";
						return false;
					}
					out = static_cast<std::uint8_t>(data[pos++]);
					return true;
				}

				/** A NUL-terminated string, Code Page 437 or UTF-8 behind a `0xff`
				 * prefix, which comes out as UTF-8. `what` names it in an error. */
				bool String(std::string& out, const char* what) {
					auto end = data.find('\0', pos);
					if (end == std::string::npos) {
						error = Format("a {0} runs past the end of the packet", what);
						return false;
					}
					std::string raw = data.substr(pos, end - pos);
					pos = end + 1;
					if (!raw.empty() && static_cast<unsigned char>(raw[0]) == 0xFF) {
						out = raw.substr(1);
						if (!IsWellFormedUTF8(out)) {
							error = Format("a {0} is not well-formed UTF-8", what);
							return false;
						}
					} else {
						out = CP437::Decode(raw);
					}
					return true;
				}
			};

			/** One word of a typed line. */
			struct Word {
				size_t start = 0;
				size_t end = 0;
				/** It holds a double quote, so it is not a bare word. */
				bool quoted = false;
			};

			/**
			 * Splits a line on whitespace, which a pair of double quotes holds
			 * together. A line that ends on whitespace ends on an empty word, so the
			 * last word is always the one being typed.
			 */
			std::vector<Word> SplitWords(const std::string& text) {
				std::vector<Word> words;
				bool inWord = false;
				bool inQuote = false;
				Word word;
				for (size_t i = 0; i < text.size(); i++) {
					char c = text[i];
					if (IsSpace(c) && !inQuote) {
						if (inWord) {
							word.end = i;
							words.push_back(word);
							inWord = false;
						}
						continue;
					}
					if (!inWord) {
						word = Word();
						word.start = i;
						inWord = true;
					}
					if (c == '"') {
						word.quoted = true;
						inQuote = !inQuote;
					}
				}
				if (inWord) {
					word.end = text.size();
					words.push_back(word);
				} else {
					word = Word();
					word.start = word.end = text.size();
					words.push_back(word);
				}
				return words;
			}

			bool IsAimToken(const std::string& word) {
				for (CommandParamType type : {CommandParamType::Player, CommandParamType::Block,
											  CommandParamType::Point, CommandParamType::Ray})
					if (word == AimToken(type))
						return true;
				return false;
			}

			bool HasName(const ServerCommand& cmd, const std::string& name) {
				return std::any_of(cmd.names.begin(), cmd.names.end(),
								   [&](const std::string& n) { return CommandNamesMatch(n, name); });
			}

			/** The listed command a line starts with, given its words. */
			const ServerCommand* CommandOf(const CommandList& list, const std::string& text,
										   const std::vector<Word>& words) {
				const Word& w = words[0];
				if (w.start != 0 || w.quoted || w.end < 2 || text[0] != '/')
					return nullptr;
				return list.Find(text.substr(1, w.end - 1));
			}
		} // namespace

		int CommandParam::ArgumentCount() const {
			switch (type) {
				case CommandParamType::Block:
				case CommandParamType::Point: return 3;
				case CommandParamType::Ray: return 6;
				default: return 1;
			}
		}

		const char* AimToken(CommandParamType type) {
			switch (type) {
				case CommandParamType::Player: return "%p";
				case CommandParamType::Block: return "%b";
				case CommandParamType::Point: return "%h";
				case CommandParamType::Ray: return "%r";
				default: return nullptr;
			}
		}

		std::string CommandParam::Label() const {
			return optional ? "[" + name + "]" : "<" + name + ">";
		}

		std::string ServerCommand::Usage() const {
			std::string out;
			for (const CommandParam& p : params) {
				if (!out.empty())
					out += ' ';
				out += p.Label();
			}
			return out;
		}

		bool CommandNamesMatch(const std::string& a, const std::string& b) {
			return a.size() == b.size() && CommandNameHasPrefix(a, b);
		}

		bool CommandNameHasPrefix(const std::string& name, const std::string& prefix) {
			if (prefix.size() > name.size())
				return false;
			for (size_t i = 0; i < prefix.size(); i++)
				if (LowerASCII(name[i]) != LowerASCII(prefix[i]))
					return false;
			return true;
		}

		const ServerCommand* CommandList::Find(const std::string& name) const {
			for (const ServerCommand& cmd : commands)
				if (HasName(cmd, name))
					return &cmd;
			return nullptr;
		}

		void CommandList::Remove(const std::string& name) {
			commands.erase(
			  std::remove_if(commands.begin(), commands.end(),
							 [&](const ServerCommand& cmd) { return HasName(cmd, name); }),
			  commands.end());
		}

		void CommandList::Add(ServerCommand command) {
			auto shares = [&](const ServerCommand& cmd) {
				return std::any_of(command.names.begin(), command.names.end(),
								   [&](const std::string& n) { return HasName(cmd, n); });
			};
			auto first = std::find_if(commands.begin(), commands.end(), shares);
			if (first == commands.end()) {
				commands.push_back(std::move(command));
				return;
			}
			commands.erase(std::remove_if(first + 1, commands.end(), shares), commands.end());
			*first = std::move(command);
		}

		stmp::optional<std::vector<ServerCommand>> ParseCommands(const std::string& data,
																 std::string& error) {
			Reader r(data);
			std::vector<ServerCommand> commands;

			auto fail = [&]() -> stmp::optional<std::vector<ServerCommand>> {
				error = r.error;
				return {};
			};

			while (!r.AtEnd()) {
				ServerCommand cmd;
				std::uint8_t nameCount, paramCount;
				if (!r.Byte(nameCount))
					return fail();
				if (nameCount == 0) {
					r.error = "a command has no name";
					return fail();
				}
				cmd.names.resize(nameCount);
				for (std::string& name : cmd.names)
					if (!r.String(name, "command name"))
						return fail();
				if (!r.String(cmd.help, "help text") || !r.Byte(paramCount))
					return fail();

				cmd.params.resize(paramCount);
				for (CommandParam& p : cmd.params) {
					std::uint8_t type, flags;
					if (!r.Byte(type) || !r.Byte(flags) || !r.String(p.name, "param name"))
						return fail();
					// A type from a later version is typed as text; reserved flags
					// are ignored.
					p.type = type <= static_cast<std::uint8_t>(CommandParamType::Ray)
							   ? static_cast<CommandParamType>(type)
							   : CommandParamType::Text;
					p.optional = (flags & kParamFlagOptional) != 0;
					p.secret = (flags & kParamFlagSecret) != 0;

					if (p.type == CommandParamType::Choice) {
						std::uint8_t choiceCount;
						if (!r.Byte(choiceCount))
							return fail();
						p.choices.resize(choiceCount);
						for (std::string& choice : p.choices)
							if (!r.String(choice, "choice"))
								return fail();
					}
				}
				commands.push_back(std::move(cmd));
			}

			return commands;
		}

		stmp::optional<std::vector<std::string>> ParseCommandNames(const std::string& data,
																   std::string& error) {
			Reader r(data);
			std::vector<std::string> names;
			while (!r.AtEnd()) {
				std::string name;
				if (!r.String(name, "command name")) {
					error = r.error;
					return {};
				}
				names.push_back(std::move(name));
			}
			return names;
		}

		CommandLineCursor LocateCommandArgument(const CommandList& list, const std::string& text) {
			CommandLineCursor cursor;
			std::vector<Word> words = SplitWords(text);
			const ServerCommand* cmd = CommandOf(list, text, words);
			// The name itself is still being typed until a space follows it.
			if (!cmd || words.size() < 2)
				return cursor;
			cursor.command = cmd;

			// Each word fills one argument of the param it falls on, except a
			// param's own aim token, which fills all of it at once. A text that
			// comes last takes every word left.
			size_t param = 0;
			int filled = 0;
			for (size_t i = 1; i < words.size(); i++) {
				const Word& w = words[i];
				const bool last = (i + 1 == words.size());
				const CommandParam* p = param < cmd->params.size() ? &cmd->params[param] : nullptr;

				if (p && p->secret && cursor.secretStart < 0 && w.end > w.start)
					cursor.secretStart = static_cast<int>(w.start);

				if (last) {
					cursor.param = p;
					cursor.wordStart = w.start;
					cursor.word = text.substr(w.start, w.end - w.start);
					break;
				}
				if (!p)
					continue;

				std::string word = text.substr(w.start, w.end - w.start);
				const char* token = AimToken(p->type);
				const bool takesRest =
				  p->type == CommandParamType::Text && param + 1 == cmd->params.size();
				if (filled == 0 && token && word == token) {
					param++;
				} else if (!takesRest && ++filled >= p->ArgumentCount()) {
					param++;
					filled = 0;
				}
			}
			return cursor;
		}

		std::string QuoteCommandArgument(const std::string& arg) {
			if (std::none_of(arg.begin(), arg.end(), IsSpace))
				return arg;
			return "\"" + arg + "\"";
		}

		bool ExpandCommandLine(const CommandList& list, const std::string& line,
							   const std::function<std::string(const std::string& token)>& valueOf,
							   std::string& out, std::string& emptyToken) {
			std::vector<Word> words = SplitWords(line);
			if (!CommandOf(list, line, words)) {
				out = line;
				return true;
			}

			std::string result;
			size_t copied = 0;
			for (size_t i = 1; i < words.size(); i++) {
				const Word& w = words[i];
				if (w.quoted)
					continue;
				std::string word = line.substr(w.start, w.end - w.start);
				if (!IsAimToken(word))
					continue;

				std::string value = valueOf(word);
				if (value.empty()) {
					emptyToken = word;
					return false;
				}
				result.append(line, copied, w.start - copied);
				result += value;
				copied = w.end;
			}
			result.append(line, copied, std::string::npos);
			out = std::move(result);
			return true;
		}
	} // namespace client
} // namespace spades
