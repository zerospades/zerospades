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
#include "ExtensionPacketReader.h"

#include <algorithm>

namespace spades {
	namespace client {

		namespace {
			constexpr std::uint8_t kParamFlagOptional = 1 << 0;
			constexpr std::uint8_t kParamFlagSecret = 1 << 1;

			char LowerASCII(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

			bool IsSpace(char c) {
				return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
			}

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
				if (!inWord) {
					word = Word();
					word.start = text.size();
				}
				word.end = text.size();
				words.push_back(word);
				return words;
			}

			constexpr CommandParamType kAimedTypes[] = {CommandParamType::Player,
														 CommandParamType::Block,
														 CommandParamType::Point,
														 CommandParamType::Ray};

			/** The type whose aim token a word is, or null for any other word. */
			const CommandParamType* AimedType(const std::string& word) {
				for (const CommandParamType& type : kAimedTypes)
					if (word == AimToken(type))
						return &type;
				return nullptr;
			}

			/** How many arguments a word stands for: an aim token for as many as it
			 * expands to, any other word for itself. */
			int ArgumentsIn(const std::string& word) {
				const CommandParamType* type = AimedType(word);
				return type ? ArgumentCount(*type) : 1;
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

		int ArgumentCount(CommandParamType type) {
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
			ExtensionPacketReader r(data);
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
					// A reserved type has no fields of its own and is typed as text;
					// reserved flags are ignored.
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
				// An optional param may be left out, and what is typed in its place is
				// then the secret that follows it.
				for (size_t i = cmd.params.size(); i-- > 1;)
					if (cmd.params[i].secret && cmd.params[i - 1].optional)
						cmd.params[i - 1].secret = true;
				commands.push_back(std::move(cmd));
			}

			return commands;
		}

		stmp::optional<std::vector<std::string>> ParseCommandNames(const std::string& data,
																   std::string& error) {
			ExtensionPacketReader r(data);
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

			// Each word fills one argument of the param it falls on, and an aim
			// token as many as it expands to. A text that comes last takes every
			// word left.
			size_t param = 0;
			int filled = 0;
			for (size_t i = 1; i < words.size(); i++) {
				const Word& w = words[i];
				const bool last = (i + 1 == words.size());
				const CommandParam* p = param < cmd->params.size() ? &cmd->params[param] : nullptr;

				if (p && p->secret && cursor.secretStart < 0)
					cursor.secretStart = static_cast<int>(w.start);

				if (last) {
					cursor.param = p;
					cursor.wordStart = w.start;
					cursor.word = text.substr(w.start, w.end - w.start);
					break;
				}
				if (!p)
					continue;

				// The arguments of the word fill the current param and spill into
				// the next ones.
				int args = ArgumentsIn(text.substr(w.start, w.end - w.start));
				while (args > 0 && param < cmd->params.size()) {
					const CommandParamType type = cmd->params[param].type;
					if (type == CommandParamType::Text && param + 1 == cmd->params.size())
						break;
					const int taken = std::min(args, ArgumentCount(type) - filled);
					args -= taken;
					filled += taken;
					if (filled == ArgumentCount(type)) {
						param++;
						filled = 0;
					}
				}
			}
			return cursor;
		}

		std::string QuoteCommandArgument(const std::string& arg) {
			if (std::none_of(arg.begin(), arg.end(), IsSpace))
				return arg;
			return "\"" + arg + "\"";
		}

		ExpandedCommandLine ExpandCommandLine(const CommandList& list, const std::string& line,
											  const PieAim& aim) {
			std::vector<Word> words = SplitWords(line);
			if (!CommandOf(list, line, words))
				return {line, {}};

			std::string result;
			size_t copied = 0;
			for (size_t i = 1; i < words.size(); i++) {
				const Word& w = words[i];
				if (w.quoted)
					continue;
				std::string word = line.substr(w.start, w.end - w.start);
				if (!AimedType(word))
					continue;

				std::string value = ExpandPieText(word, aim);
				if (value.empty())
					return {{}, word};
				result.append(line, copied, w.start - copied);
				result += value;
				copied = w.end;
			}
			result.append(line, copied, std::string::npos);
			return {result, {}};
		}
	} // namespace client
} // namespace spades
