/*
 Copyright (c) 2026 Fran6nd, ZeroSpades developers.

 This file is part of ZeroSpades, a fork of OpenSpades.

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
#include <vector>

#include <Gui/UI/MainScreen/DemoListView.h>
#include <Gui/UI/MainScreen/EditorBrowserPanel.h>
#include <Gui/UI/MainScreen/ModListView.h>
#include <Gui/UI/MainScreen/ServerListView.h>
#include <Gui/UI/Settings/PreferenceView.h>
#include <Gui/UI/Widgets/Button.h>
#include <Gui/UI/Widgets/Field.h>
#include <Gui/UI/Widgets/Label.h>
#include <Gui/UI/Widgets/TabStrip.h>

namespace spades {
	namespace gui {
		class MainScreenUI;
		class MainScreenHelper;
		class ModsScreenHelper;

		/** A `SimpleButton` decorated with the refresh arrow icon. */
		class RefreshButton : public ui::SimpleButton {
		public:
			RefreshButton(ui::UIManager* manager) : ui::SimpleButton(manager) {}
			void Render() override;
		};

		/** A toggle `SimpleButton` used for protocol selection/filtering. */
		class ProtocolButton : public ui::SimpleButton {
		public:
			ProtocolButton(ui::UIManager* manager) : ui::SimpleButton(manager) { toggle = true; }
		};

		/** Transparent container panel used for tab switching. */
		class TabPanel : public ui::UIElement {
		public:
			TabPanel(ui::UIManager* manager) : ui::UIElement(manager) {}
		};

		/**
		 * The part of the main menu that survives a rebuild. Everything else either
		 * lives in config (the quick-connect address, the protocol choice) or in the
		 * helper (the server list), and comes back on its own.
		 */
		struct MainScreenMainMenuState {
			int activeTabIndex = 0;
		};

		/** The main menu: server browser, demo browser, mod manager, footer. */
		class MainScreenMainMenu : public ui::UIElement {
			MainScreenUI* ui;         // weak
			MainScreenHelper* helper; // weak

			ui::Field* addressField;

			ui::Button* protocol3Button;
			ui::Button* protocol4Button;

			ui::Button* filterProtocol3Button;
			ui::Button* filterProtocol4Button;
			ui::Button* filterFullButton;
			ui::Field* filterField;
			ui::Button* filterListButton;
			/** URL of the only server list to show; empty shows all of them. */
			std::string filterListUrl;

			ui::ListView* serverList;
			MainScreenServerListLoadingView* loadingView;
			MainScreenServerListErrorView* errorView;
			bool loading = false, loaded = false;

			Handle<ServerListModel> currentServerListModel;
			int serverListUpdateTimer = 5;
			std::string selectedMapName;

			TabPanel* serverPanel;

			// Demo tab state
			TabPanel* demoPanel;
			ui::ListView* demoList;
			Handle<DemoListModel> currentDemoListModel;
			std::string selectedDemoPath;
			ui::Field* demoNameField;
			ui::Button* demoPlayButton;
			ui::Button* demoDeleteButton;
			ui::Button* demoRenameButton;

			// Demo list column widths (pixels)
			float demoDateColWidth;
			float demoModeColWidth;
			float demoMapColWidth;
			float demoSizeColWidth;
			float demoContentsWidth;

			// Editor tab state (self-contained file-browser panel)
			EditorBrowserPanel* editorPanel;

			// Mods tab state
			Handle<ModsScreenHelper> modsHelper;
			TabPanel* modsPanel;
			ui::ListView* modsList;
			ui::Button* modsDownloadButton;
			ui::Button* modsApplyButton;
			ui::Button* modsResetButton;
			ui::Label* modsStatusLabel;
			ModsProgressBar* modsProgressBar;
			bool modsDownloading = false;
			bool modsDirty = false; // enabled set changed this session; restart to apply
			// The official mods check's state last shown in the status line (an
			// OfficialModsChecker::State), so the line follows it when it changes.
			int modsCheckState = -1;
			float modsCheckColWidth;
			float modsOrderColWidth;
			float modsTagColWidth;
			float modsNameColWidth;
			float modsAuthorColWidth;
			float modsOfficialColWidth;
			float modsSizeColWidth;

			void OnTabChanged(ui::UIElement& sender);

		public:
			/** Re-reads the listing of the tab currently on screen. */
			void RefreshVisibleTab();

		private:
			int EnabledIndex(const std::vector<std::string>& enabled, const std::string& name);
			void UpdateModsStatus();
			void OnDownloadModsPressed(ui::UIElement& sender);
			// Switches to the Mods tab and offers to download the official mods.
			void OfferOfficialModsDownload();
			void OnDownloadConfirmed(ui::UIElement& sender);
			void OnApplyModsPressed(ui::UIElement& sender);
			void OnResetModsPressed(ui::UIElement& sender);
			void OnResetConfirmed(ui::UIElement& sender);
			void OnModToggle(const std::string& modName);
			void CheckModsRefresh();

			void DemoListItemActivated(const std::string& filename);
			void DemoListItemDoubleClicked(const std::string& filename);
			void PlaySelectedDemo();
			void OnPlayDemoPressed(ui::UIElement& sender);
			void OnDeleteDemoPressed(ui::UIElement& sender);
			void OnDeleteConfirmClosed(ui::UIElement& sender);
			void OnRenameDemoPressed(ui::UIElement& sender);
			void OnRenameScreenClosed(ui::UIElement& sender);

			void ServerListItemActivated(MainScreenServerItem& item);
			void ServerListItemDoubleClicked(MainScreenServerItem& item);
			void ServerListItemRightClicked(MainScreenServerItem& item);

			void SortServerList(int keyId);
			void UpdateServerList(bool refresh = true);
			void ShowServerListFilter();
			void UpdateServerListFilterCaption();
			void CheckServerList();

			void OnAddressChanged(ui::UIElement& sender);
			void SetProtocolVersion(int ver);

			void ConfirmQuit();
			void OnQuitPressed(ui::UIElement& sender);
			void OnCreditsPressed(ui::UIElement& sender);
			void OnSetupPressed(ui::UIElement& sender);
			void OpenLink(const std::string& url);
			void Connect();

		public:
			MainScreenMainMenu(MainScreenUI* ui);

			void LoadServerList();
			void LoadDemoList();
			void LoadModList();

			MainScreenMainMenuState GetState();
			void SetState(const MainScreenMainMenuState& state);

			/** Opens the preferences window, on `state`'s tab and rows if given. */
			void OpenSetup(Handle<PreferenceViewPersistedState> state = {});

			void HotKey(const std::string& key) override;
			void Render() override;
		};
	} // namespace gui
} // namespace spades
