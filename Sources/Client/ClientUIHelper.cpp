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

#include "ClientUIHelper.h"
#include "Client.h"
#include "ClientUI.h"
#include "World.h"

namespace spades {
	namespace client {
		ClientUIHelper::ClientUIHelper(ClientUI* ui) : ui(ui) {}

		void ClientUIHelper::ClientUIDestroyed() { ui = NULL; }

		bool ClientUIHelper::SayGlobal(const std::string& text) {
			if (!ui) return true;
			return ui->SendChat(text, true);
		}

		bool ClientUIHelper::SayTeam(const std::string& text) {
			if (!ui) return true;
			return ui->SendChat(text, false);
		}

		const CommandList* ClientUIHelper::GetServerCommands() const {
			return (ui && ui->client) ? &ui->client->GetServerCommands() : nullptr;
		}

		std::vector<std::pair<int, std::string>> ClientUIHelper::GetPlayers() const {
			std::vector<std::pair<int, std::string>> out;
			World* world = (ui && ui->client) ? ui->client->GetWorld() : nullptr;
			if (!world)
				return out;
			for (size_t i = 0; i < world->GetNumPlayerSlots(); i++)
				if (world->GetPlayer(static_cast<unsigned int>(i)))
					out.emplace_back(static_cast<int>(i), world->GetPlayerName(static_cast<int>(i)));
			return out;
		}

		void ClientUIHelper::AlertNotice(const std::string& text) {
			if (!ui) return;
			ui->AlertNotice(text);
		}

		void ClientUIHelper::AlertWarning(const std::string& text) {
			if (!ui) return;
			ui->AlertWarning(text);
		}

		void ClientUIHelper::AlertError(const std::string& text) {
			if (!ui) return;
			ui->AlertError(text);
		}

		bool ClientUIHelper::HasLocalPlayer() const {
			return ui && ui->client && ui->client->HasLocalPlayer();
		}

		bool ClientUIHelper::IsDemoMode() const {
			return ui && ui->client && ui->client->IsDemoMode();
		}

		float ClientUIHelper::GetClientTime() const {
			return (ui && ui->client) ? ui->client->GetTime() : 0.0F;
		}
		
		std::string ClientUIHelper::GetServerName() const {
			return (ui && ui->client) ? ui->client->GetServerName() : std::string();
		}

		std::string ClientUIHelper::GetGameMode() const {
			return (ui && ui->client) ? ui->client->GetGameMode() : std::string();
		}
		
		std::vector<ServerExtensionInfo> ClientUIHelper::GetServerExtensions() const {
			return (ui && ui->client) ? ui->client->GetServerExtensions()
									  : std::vector<ServerExtensionInfo>();
		}
	} // namespace client
} // namespace spades