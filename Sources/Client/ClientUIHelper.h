/*
 Copyright (c) 2013 yvt
 Portion of the code is based on Serverbrowser.cpp.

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
 along with OpenSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

#pragma once

#include <string>
#include <utility>
#include <vector>

#include <Core/RefCountedObject.h>

namespace spades {
	namespace client {
		class ClientUI;
		class CommandList;
		struct ServerExtensionInfo;
		class ClientUIHelper : public RefCountedObject {

			friend class ClientUI;

			ClientUI* ui;

		public:
			ClientUIHelper(ClientUI*);
			void ClientUIDestroyed();

			/** Both return false when the line was not sent and must stay in the
			 * composer; the player was told why. True otherwise, also when there was
			 * nothing to send it through. */
			bool SayGlobal(const std::string&);
			bool SayTeam(const std::string&);

			/** The commands the server listed, or null when there is no client. */
			const CommandList* GetServerCommands() const;
			/** The players in the game, as id and name, by id. */
			std::vector<std::pair<int, std::string>> GetPlayers() const;

			void AlertNotice(const std::string&);
			void AlertWarning(const std::string&);
			void AlertError(const std::string&);

			bool HasLocalPlayer() const;
			bool IsDemoMode() const;

			float GetClientTime() const;
			
			std::string GetServerName() const;
			/** Game mode announced by the server list; empty if unknown. */
			std::string GetGameMode() const;
			
			std::vector<ServerExtensionInfo> GetServerExtensions() const;
		};
	} // namespace client
} // namespace spades