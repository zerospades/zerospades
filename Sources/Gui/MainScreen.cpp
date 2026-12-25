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

#include "DocumentTypes.h"
#include "UI/Editor/KV6/KV6EditorView.h"
#include "MainScreen.h"
#include "MainScreenHelper.h"
#include <Client/Client.h>
#include <Client/Fonts.h>
#include <Client/IAudioDevice.h>
#include <Client/IRenderer.h>
#include <Core/Exception.h>
#include <Core/Settings.h>
#include <Core/Strings.h>
#include <Gui/UI/MainScreen/MainScreenUI.h>
#include <ScriptBindings/ScriptManager.h>

DEFINE_SPADES_SETTING(cg_playerName, "Deuce");

namespace spades {
	namespace gui {
		MainScreen::MainScreen(Handle<client::IRenderer> _renderer,
		                       Handle<client::IAudioDevice> _audioDevice,
		                       Handle<client::FontManager> _fontManager,
		                       const std::string& openDocumentPath,
		                       const std::string& serverAddress)
		    : renderer(std::move(_renderer)),
		      audioDevice(std::move(_audioDevice)),
		      fontManager(std::move(_fontManager)),
		      pendingDocumentPath(openDocumentPath),
		      pendingServerAddress(serverAddress),
		      startedForTarget(!openDocumentPath.empty() || !serverAddress.empty()) {
			SPADES_MARK_FUNCTION();
			if (!renderer)
				SPInvalidArgument("renderer");
			if (!audioDevice)
				SPInvalidArgument("audioDevice");
			if (!fontManager)
				SPInvalidArgument("fontManager");

			helper = new MainScreenHelper(this);

			// first call to RunFrame tends to have larger dt value.
			// so this value is set in the first call.
			timeToStartInitialization = 1000.0F;
		}

		MainScreen::~MainScreen() {
			SPADES_MARK_FUNCTION();
			helper->MainScreenDestroyed();
		}

		// Restores renderer's state (game map, fog color)
		// after returning from the game client.
		void MainScreen::RestoreRenderer() {
			if (ui) {
				ui->SetupRenderer();
				// A subview may have written files the visible tab lists (a saved
				// model, a recorded demo), so the listing is re-read here.
				ui->OnReturnedToMenu();
			}
		}

		std::string MainScreen::OpenEditor(const std::string& path, bool isNew,
		                                   SoftwareCursor* cursor) {
			const DocumentType* type = FindDocumentType(path);
			if (!type || !type->editable)
				return UnsupportedDocumentMessage();
			try {
				switch (type->kind) {
					case DocumentKind::Model:
						subview = Handle<KV6EditorView>::New(&*renderer, &*audioDevice,
						                                     &*fontManager, cursor, path, isNew)
						            .Cast<View>();
						return "";
					case DocumentKind::Scene:
					case DocumentKind::Map: break; // no editor for these yet
				}
			} catch (const std::exception& ex) {
				SPLog("[!] Error while opening the editor: %s", ex.what());
				return ex.what();
			}
			// A type marked editable with no editor behind it is a table mistake,
			// said as one rather than as the player's.
			SPLog("[!] No editor opens %s files", type->extension);
			return UnsupportedDocumentMessage();
		}

		bool MainScreen::NeedsAbsoluteMouseCoordinate() {
			SPADES_MARK_FUNCTION();
			if (subview)
				return subview->NeedsAbsoluteMouseCoordinate();

			return true;
		}

		void MainScreen::MouseEvent(float x, float y) {
			SPADES_MARK_FUNCTION();
			if (subview) {
				subview->MouseEvent(x, y);
				return;
			}
			if (!ui)
				return;

			ui->MouseEvent(x, y);
		}

		void MainScreen::WheelEvent(float x, float y) {
			SPADES_MARK_FUNCTION();
			if (subview) {
				subview->WheelEvent(x, y);
				return;
			}
			if (!ui)
				return;

			ui->WheelEvent(x, y);
		}

		void MainScreen::KeyEvent(const std::string& key, bool down) {
			SPADES_MARK_FUNCTION();
			if (subview) {
				subview->KeyEvent(key, down);
				return;
			}
			if (!ui)
				return;
			ui->KeyEvent(key, down);
		}

		void MainScreen::TextInputEvent(const std::string& ch) {
			SPADES_MARK_FUNCTION();
			if (subview) {
				subview->TextInputEvent(ch);
				return;
			}
			if (!ui)
				return;
			ui->TextInputEvent(ch);
		}

		void MainScreen::TextEditingEvent(const std::string& ch, int start, int len) {
			SPADES_MARK_FUNCTION();
			if (subview) {
				subview->TextEditingEvent(ch, start, len);
				return;
			}
			if (!ui)
				return;
			ui->TextEditingEvent(ch, start, len);
		}

		bool MainScreen::AcceptsTextInput() {
			SPADES_MARK_FUNCTION();
			if (subview)
				return subview->AcceptsTextInput();
			if (!ui)
				return false;
			return ui->AcceptsTextInput();
		}

		AABB2 MainScreen::GetTextInputRect() {
			SPADES_MARK_FUNCTION();
			if (subview)
				return subview->GetTextInputRect();
			if (!ui)
				return AABB2();
			return ui->GetTextInputRect();
		}

		bool MainScreen::WantsToBeClosed() {
			SPADES_MARK_FUNCTION();
			if (!ui)
				return false;
			return ui->WantsToBeClosed();
		}

		void MainScreen::DrawStartupScreen() {
			SPADES_MARK_FUNCTION();
			Handle<client::IImage> img;
			Vector2 pos, size;

			float sw = renderer->ScreenWidth();
			float sh = renderer->ScreenHeight();

			renderer->SetColorAlphaPremultiplied(MakeVector4(0, 0, 0, 1));
			renderer->DrawImage(nullptr, AABB2(0, 0, sw, sh));

			img = renderer->RegisterImage("Gfx/Title/Logo.png");
			size = {img->GetWidth(), img->GetHeight()};
			size *= std::min(1.0F, sw / size.x);
			size *= std::min(1.0F, sh / size.y);
			pos = (MakeVector2(sw, sh) - size) * 0.5F;
			renderer->SetColorAlphaPremultiplied(MakeVector4(1, 1, 1, 1));
			renderer->DrawImage(img, AABB2(pos.x, pos.y, size.x, size.y));

			std::string str = _Tr("MainScreen", "NOW LOADING");
			client::IFont& font = fontManager->GetGuiFont();
			size = font.Measure(str);
			pos = MakeVector2(sw - 16.0F, sh - 16.0F);
			pos -= size;
			font.DrawShadow(str, pos, 1.0F, MakeVector4(1, 1, 1, 1), MakeVector4(0, 0, 0, 0.5));
		}

		void MainScreen::RunFrame(float dt) {
			SPADES_MARK_FUNCTION();
			if (subview) {
				try {
					subview->RunFrame(dt);
					return;
				} catch (const std::exception& ex) {
					SPLog("[!] Error while running a game client: %s", ex.what());
					subview->Closing();
					subview = NULL;
					RestoreRenderer();
					helper->errorMessage = ex.what();
				}
			}

			if (timeToStartInitialization > 100.0F)
				timeToStartInitialization = 0.2F;
			if (timeToStartInitialization > 0.0F) {
				DrawStartupScreen();

				timeToStartInitialization -= dt;
				if (timeToStartInitialization <= 0.0F) {
					DoInit(); // do init
					// Init may have gone straight to a subview (a model to open):
					// this frame is that view's, not the menu's, and drawing the menu
					// here would show it for a frame on the way past.
					if (subview)
						return;
				} else {
					return;
				}
			}

			helper->Update();

			// `DoInit` either sets `ui` or throws, so this should not fire. Guard it
			// anyway, so that an init path which ever leaves `ui` unset stops here
			// instead of dereferencing null.
			if (!ui)
				return;

			ui->RunFrame(dt);
		}

		// Runs after the runner has presented the frame: this is where the game client
		// is torn down, so the renderer state it leaves behind is never swapped in.
		void MainScreen::RunFrameLate(float dt) {
			SPADES_MARK_FUNCTION();
			// Started to open a model: go straight to the editor, so opening one
			// from a terminal or a file manager lands where the file belongs rather
			// than in the menus. Once a first frame has been presented, as when
			// the editor is opened from the menus: an editor drawing the window's
			// very first frame drew into no framebuffer, which GL refused.
			if (ui && !subview && !pendingDocumentPath.empty()) {
				std::string path;
				path.swap(pendingDocumentPath); // opened once, not on every return here
				OpenDocumentFile(path);
				return;
			}
			// Asked by the desktop to join a server: from here, where a game client
			// may be created, and once the menus are idle, as a click on Connect
			// needs them to be. A dialog that is up is answered first.
			const bool menuIdle = helper->menuIdle;
			helper->menuIdle = false;
			if (ui && !subview && menuIdle && !pendingServerAddress.empty()) {
				std::string address;
				address.swap(pendingServerAddress);
				SPLog("Joining '%s', as the desktop asked", address.c_str());
				// Through the helper, which is what a click in the server list
				// goes through: it names the server on the loading screen. With
				// protocol 0.75 (3), unless the address ends with another.
				std::string msg = helper->ConnectServer(address, 3);
				if (!msg.empty())
					helper->errorMessage = msg;
				return;
			}
			if (!subview)
				return;

			try {
				subview->RunFrameLate(dt);
				if (!subview->WantsToBeClosed())
					return;

				subview->Closing();
				subview = NULL;
				RestoreRenderer();
			} catch (const std::exception& ex) {
				SPLog("[!] Error while running a game client: %s", ex.what());
				subview->Closing();
				subview = NULL;
				RestoreRenderer();
				helper->errorMessage = ex.what();
			}
		}

		void MainScreen::DoInit() {
			SPADES_MARK_FUNCTION();
			try {
				renderer->Init();

				ui = Handle<MainScreenUI>::New(renderer.GetPointerOrNull(),
				                               audioDevice.GetPointerOrNull(),
				                               fontManager.GetPointerOrNull(),
				                               helper.GetPointerOrNull());
			} catch (const std::exception& ex) {
				// Let the failure reach the top-level handler, but name the phase in
				// SystemMessages.log first: a failure here leaves the startup screen as
				// the last presented frame, which is otherwise hard to tell apart from
				// a hang.
				SPLog("[!] Failed to initialize the main screen UI: %s", ex.what());
				throw;
			}

		}

		void MainScreen::OpenServerAddress(const std::string& address) {
			SPADES_MARK_FUNCTION();
			// A game or an editor is not left for a link: whoever is in one
			// would lose it to a click made somewhere else.
			if (subview) {
				SPLog("Not joining '%s': a game or an editor is open", address.c_str());
				return;
			}
			pendingServerAddress = address;
		}

		void MainScreen::OpenDocumentFile(const std::string& path) {
			SPADES_MARK_FUNCTION();
			SPLog("Opening '%s' in its editor", path.c_str());
			std::string msg = OpenEditor(path, false, nullptr);
			if (!msg.empty()) {
				SPLog("[!] Could not open the editor: %s", msg.c_str());
				helper->errorMessage = msg;
			}
		}

		void MainScreen::Closing() {
			SPADES_MARK_FUNCTION();
			if (subview) {
				subview->Closing();
				subview = NULL;
			}

			if (!ui)
				return;

			ui->Closing();
		}

		bool MainScreen::ExecCommand(const Handle<ConsoleCommand>& cmd) {
			SPADES_MARK_FUNCTION();
			if (subview)
				return subview->ExecCommand(cmd);

			return View::ExecCommand(cmd);
		}

		Handle<ConsoleCommandCandidateIterator>
		MainScreen::AutocompleteCommandName(const std::string& name) {
			SPADES_MARK_FUNCTION();
			if (subview) {
				return subview->AutocompleteCommandName(name);
			}
			return View::AutocompleteCommandName(name);
		}

		std::string MainScreen::Connect(const ServerAddress& host) {
			try {
				subview = Handle<client::Client>::New(&*renderer, &*audioDevice, host, fontManager)
				            .Cast<View>();
			} catch (const std::exception& ex) {
				SPLog("[!] Error while initializing a game client: %s", ex.what());
				return ex.what();
			}
			return "";
		}

		std::string MainScreen::PlayDemo(const std::string& demoPath) {
			try {
				subview = Handle<client::Client>::New(&*renderer, &*audioDevice,
				              ServerAddress(), fontManager, demoPath)
				            .Cast<View>();
			} catch (const std::exception& ex) {
				SPLog("[!] Error starting demo playback: %s", ex.what());
				return ex.what();
			}
			return "";
		}
	} // namespace gui
} // namespace spades
