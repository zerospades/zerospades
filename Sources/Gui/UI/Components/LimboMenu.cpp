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

#include "LimboMenu.h"
#include "SoftwareCursor.h"
#include <Client/IRenderer.h>
#include <Client/Fonts.h>
#include <Client/IFont.h>
#include <Client/IModel.h>
#include <Core/Strings.h>
#include <algorithm>
#include <cmath>

namespace spades {
	namespace gui {
		namespace {
			const int kSpectatorTeam = ILimboMenuHost::SpectatorTeam;
			const int kTeamRows = 3;

			/** Shortens `str`, whole characters at a time, until it is no wider than `maxWidth`. */
			std::string FitText(client::IFont& font, std::string str, float maxWidth) {
				while (!str.empty() && font.Measure(str).x > maxWidth) {
					size_t len = str.size() - 1;
					while (len > 0 && (static_cast<uint8_t>(str[len]) & 0xC0) == 0x80)
						len--;
					str.resize(len);
				}
				return str;
			}
			WeaponType WeaponOf(MenuItemType type) {
				switch (type) {
					case MenuItemType::WeaponRifle: return RIFLE_WEAPON;
					case MenuItemType::WeaponSMG: return SMG_WEAPON;
					default: return SHOTGUN_WEAPON;
				}
			}
			/** The model shown for a weapon */
			const char* WeaponModelPathOf(WeaponType weapon) {
				switch (weapon) {
					case RIFLE_WEAPON: return "Models/Weapons/Rifle/Weapon.kv6";
					case SMG_WEAPON: return "Models/Weapons/SMG/Weapon.kv6";
					default: return "Models/Weapons/Shotgun/Weapon.kv6";
				}
			}
		} // namespace

		LimboMenu::LimboMenu(Handle<ILimboMenuHost> host, client::IRenderer& renderer,
							 client::FontManager& fontManager, SoftwareCursor& cursor)
		    : host(host), renderer(&renderer), fontManager(&fontManager), cursor(cursor) {}

		LimboMenu::~LimboMenu() {}

		void LimboMenu::Open() {
			if (!host)
				return;

			RecalculateLayout();
			BuildItems();

			// Last, so the menu is never observably active while half-built.
			isActive = true;
		}

		void LimboMenu::BuildItems() {
			prevSelectedItem = -1;
			items.clear();

			// The spectators take the place after the last team. Past what two
			// columns hold, their last two places are the next page and the spectators.
			numTeams = std::max(host->GetNumTeams(), 1);
			teamColumns = (numTeams < kTeamRows) ? 1 : 2;
			teamsPerPage = numTeams;
			if (numTeams + 1 > teamColumns * kTeamRows)
				teamsPerPage = teamColumns * kTeamRows - 2;

			const int selectedTeam = host->GetSelectedTeam();
			teamPage = (selectedTeam < numTeams) ? selectedTeam / teamsPerPage : 0;

			const AABB2 empty = AABB2(0.0F, 0.0F, 0.0F, 0.0F);
			for (int team = 0; team < numTeams; team++) {
				items.push_back(MenuItem(MenuItemType::Team, empty, host->GetTeamName(team)));
				items.back().team = team;
			}
			items.push_back(MenuItem(MenuItemType::TeamPage, empty, ""));
			items.push_back(MenuItem(MenuItemType::TeamSpectator, empty, _Tr("Client", "Spectator")));
			items.push_back(MenuItem(MenuItemType::WeaponRifle, empty, _Tr("Client", "Rifle")));
			items.push_back(MenuItem(MenuItemType::WeaponSMG, empty, _Tr("Client", "SMG")));
			items.push_back(MenuItem(MenuItemType::WeaponShotgun, empty, _Tr("Client", "Shotgun")));
			items.push_back(MenuItem(MenuItemType::Spawn, empty, _Tr("Client", "Spawn")));
			items.push_back(MenuItem(MenuItemType::Close, empty, "X"));

			// Rects, visibility and hover are always derived, never duplicated here:
			// the same passes that keep the menu right every frame also seed it, so
			// the frame it opens on draws exactly what any later frame would.
			RecalculateItemRects();
			UpdateItemVisibility();
			UpdateHover();
		}

		AABB2 LimboMenu::GetTeamCellRect(int cell) const {
			const float gap = cachedLayout.rowHeight - cachedLayout.menuHeight;
			const float width =
			  (cachedLayout.menuWidth - gap * (teamColumns - 1)) / static_cast<float>(teamColumns);
			return AABB2(cachedLayout.teamX + (width + gap) * static_cast<float>(cell / kTeamRows),
						 cachedLayout.firstY + cachedLayout.rowHeight * static_cast<float>(cell % kTeamRows),
						 width, cachedLayout.menuHeight);
		}

		void LimboMenu::Close() {
			isActive = false;
			items.clear();
		}

		void LimboMenu::RecalculateLayout() {
			cachedLayout.screenWidth = renderer->ScreenWidth();
			cachedLayout.screenHeight = renderer->ScreenHeight();

			cachedLayout.contentsWidth = cachedLayout.screenWidth - 8.0F;
			float maxContentsWidth = 800.0F;
			if (cachedLayout.contentsWidth > maxContentsWidth)
				cachedLayout.contentsWidth = maxContentsWidth;

			cachedLayout.left = (cachedLayout.screenWidth - cachedLayout.contentsWidth) * 0.5F;
			cachedLayout.top = cachedLayout.screenHeight - 150.0F;

			cachedLayout.menuHeight = 25.0F;
			cachedLayout.rowHeight = cachedLayout.menuHeight + 3.0F;
			cachedLayout.firstY = cachedLayout.top + 35.0F;

			// Left to right: team column, weapon column, preview, spawn button. The
			// spawn button keeps its place on the right (see `RecalculateItemRects`);
			// the columns shrink on narrow screens, and the preview gives way when
			// they would have to get too narrow to fit it.
			const float margin = 10.0F;
			const float minGap = 10.0F;
			const float spawnWidth = 156.0F;
			const float previewSize = 120.0F;
			const float maxColumnWidth = 200.0F;
			const float minColumnWidth = 130.0F;

			const float room = cachedLayout.contentsWidth - margin * 2.0F - spawnWidth;

			float columnWidth = std::min(maxColumnWidth, (room - previewSize - minGap * 3.0F) * 0.5F);
			cachedLayout.hasPreview = columnWidth >= minColumnWidth;
			if (!cachedLayout.hasPreview)
				columnWidth = std::min(maxColumnWidth, (room - minGap * 2.0F) * 0.5F);
			columnWidth = std::max(columnWidth, 80.0F);

			// Whatever the columns don't use is shared between the gaps.
			const float gapCount = cachedLayout.hasPreview ? 3.0F : 2.0F;
			const float blocksWidth = columnWidth * 2.0F + (cachedLayout.hasPreview ? previewSize : 0.0F);
			const float gap = std::max(minGap, (room - blocksWidth) / gapCount);

			cachedLayout.menuWidth = columnWidth;
			cachedLayout.teamX = cachedLayout.left + margin;
			cachedLayout.weapX = cachedLayout.teamX + columnWidth + gap;

			if (cachedLayout.hasPreview) {
				cachedLayout.previewRect = AABB2(cachedLayout.weapX + columnWidth + gap,
												 cachedLayout.top + 10.0F, previewSize, previewSize);
			}

			cachedLayout.isValid = true;
		}

		void LimboMenu::EnsureLayout() {
			if (cachedLayout.isValid
				&& cachedLayout.screenWidth == renderer->ScreenWidth()
				&& cachedLayout.screenHeight == renderer->ScreenHeight())
				return;

			RecalculateLayout();
			RecalculateItemRects();
		}

		void LimboMenu::UpdateItemVisibility() {
			const int selectedTeam = host->GetSelectedTeam();
			for (MenuItem& item : items) {
				switch (item.type) {
					case MenuItemType::WeaponRifle:
					case MenuItemType::WeaponSMG:
					case MenuItemType::WeaponShotgun:
						// No weapon to pick while spectating.
						item.visible = selectedTeam != kSpectatorTeam;
						break;
					case MenuItemType::Team:
						item.visible = item.team / teamsPerPage == teamPage;
						break;
					case MenuItemType::TeamPage:
						item.visible = GetNumTeamPages() > 1;
						break;
					case MenuItemType::Close:
						// Nothing to go back to until the first spawn.
						item.visible = host->HasLocalPlayer();
						break;
					default: item.visible = true;
				}
			}
		}

		void LimboMenu::RecalculateItemRects() {
			for (size_t i = 0; i < items.size(); i++) {
				MenuItem& item = items[i];
				switch (item.type) {
					case MenuItemType::Team:
						item.rect = GetTeamCellRect(item.team % teamsPerPage);
						break;
					case MenuItemType::TeamPage:
						item.rect = GetTeamCellRect(teamsPerPage);
						break;
					case MenuItemType::TeamSpectator:
						item.rect = GetTeamCellRect(GetNumTeamPages() > 1 ? teamsPerPage + 1 : numTeams);
						break;
					case MenuItemType::WeaponRifle:
						item.rect = AABB2(cachedLayout.weapX, cachedLayout.firstY, cachedLayout.menuWidth, cachedLayout.menuHeight);
						break;
					case MenuItemType::WeaponSMG:
						item.rect = AABB2(cachedLayout.weapX, cachedLayout.firstY + cachedLayout.rowHeight, cachedLayout.menuWidth, cachedLayout.menuHeight);
						break;
					case MenuItemType::WeaponShotgun:
						item.rect = AABB2(cachedLayout.weapX, cachedLayout.firstY + cachedLayout.rowHeight * 2.0F, cachedLayout.menuWidth, cachedLayout.menuHeight);
						break;
					case MenuItemType::Spawn:
						item.rect = AABB2(cachedLayout.left + cachedLayout.contentsWidth - 166.0F, cachedLayout.firstY + 4.0F, 156.0F, 64.0F);
						break;
					case MenuItemType::Close:
						item.rect = AABB2(cachedLayout.left + cachedLayout.contentsWidth - 24.0F, cachedLayout.top, 24.0F, 24.0F);
						break;
				}
			}
		}

		bool LimboMenu::KeyEvent(const std::string& key, bool down) {
			if (!isActive)
				return false;

			if (!down)
				return false;

			if (key == "LeftMouseButton") {
				// Clicks arrive during event dispatch, ahead of the frame's Update, so
				// a resize or an earlier click in the same batch could otherwise be
				// hit-tested against rects and visibility that no longer hold.
				EnsureLayout();
				UpdateItemVisibility();

				int idx = MenuButtonAt(cursor.GetPosition());
				if (idx >= 0 && idx < static_cast<int>(items.size())) {
					host->PlaySelectSound();
					HandleMenuItemSelection(items[idx]);
				}
				return true;
			}

			// Keyboard shortcuts
			if (host->GetSelectedTeam() == kSpectatorTeam && key.size() == 1 && key[0] >= '1' &&
				key[0] <= '9') {
				// While spectating the digits pick a team of the page, in its order,
				// and the one after them the spectators.
				const int place = key[0] - '1';
				const int team = teamPage * teamsPerPage + place;
				const int shown = std::min(teamsPerPage, numTeams - teamPage * teamsPerPage);
				if (place < shown)
					host->OnTeamSelected(team);
				else if (place == shown)
					host->OnSpawnPressed();
				else
					return false;
				host->PlaySelectSound();
				return true;
			}

			if (key == "1") {
				host->OnWeaponSelected(RIFLE_WEAPON);
				host->OnSpawnPressed();
				host->PlaySelectSound();
				return true;
			} else if (key == "2") {
				host->OnWeaponSelected(SMG_WEAPON);
				host->OnSpawnPressed();
				host->PlaySelectSound();
				return true;
			} else if (key == "3") {
				host->OnWeaponSelected(SHOTGUN_WEAPON);
				host->PlaySelectSound();
				host->OnSpawnPressed();
				return true;
			} else if (key == "Return" || key == "Enter") {
				host->PlaySelectSound();
				host->OnSpawnPressed();
				return true;
			} else if (key == "Escape") {
				// Unreachable today: Client_Input.cpp handles Escape before dispatch
				// reaches here. Kept because dismissing on Escape is this menu's own
				// contract, not something it should depend on a caller to provide.
				host->PlaySelectSound();
				host->OnClosePressed();
				return true;
			}

			return false;
		}

		void LimboMenu::TextInputEvent(const std::string& text) {}

		void LimboMenu::Draw() {
			if (!isActive)
				return;

			EnsureLayout();

			client::IFont& font = fontManager->GetGuiFont();

			const float left = cachedLayout.left;
			const float top = cachedLayout.top;
			const float contentsWidth = cachedLayout.contentsWidth;
			const float height = 140.0F;

			const int selectedTeam = host->GetSelectedTeam();
			const WeaponType selectedWeapon = host->GetSelectedWeapon();

			// draw background
			renderer->SetColorAlphaPremultiplied(MakeVector4(0.0F, 0.0F, 0.0F, 0.5F));
			renderer->DrawFilledRect(left, top, left + contentsWidth, top + height);

			DrawPlayerPreview();

			Vector4 color = MakeVector4(1, 1, 1, 1);
			Vector4 shadowColor = MakeVector4(0, 0, 0, 0.4F);
			Vector4 hotkeyColor = MakeVector4(1, 1, 1, 0.6F);

			{
				auto str = _Tr("Client", "Select Team:");
				Vector2 pos = {left + 10.0F, top + 10.0F};
				font.DrawShadow(str, pos, 1.0F, color, shadowColor);
			}

			if (selectedTeam != kSpectatorTeam) {
				auto str = _Tr("Client", "Select Weapon:");
				Vector2 pos = {cachedLayout.weapX, top + 10.0F};
				font.DrawShadow(str, pos, 1.0F, color, shadowColor);
			}

			for (const auto& item : items) {
				if (!item.visible)
					continue;

				bool selected = false;
				int index = 0;
				switch (item.type) {
					case MenuItemType::Team:
					case MenuItemType::TeamSpectator: {
						const bool isTeam = item.type == MenuItemType::Team;
						const int teamId = isTeam ? item.team : kSpectatorTeam;
						const int shown = std::min(teamsPerPage, numTeams - teamPage * teamsPerPage);
						selected = (selectedTeam == teamId);
						// Only while spectating do 1/2/3 pick a team; on a team they
						// pick a weapon, so the hint moves to the weapon column.
						if (selectedTeam == kSpectatorTeam)
							index = 1 + (isTeam ? item.team % teamsPerPage : shown);
						break;
					}
					case MenuItemType::WeaponRifle:
					case MenuItemType::WeaponSMG:
					case MenuItemType::WeaponShotgun: {
						WeaponType weapon = WeaponOf(item.type);
						selected = (selectedWeapon == weapon);
						index = (selectedTeam != kSpectatorTeam) ? (1 + (int)weapon) : 0;
						break;
					}
					default: selected = false;
				}

				Vector4 fillColor = MakeVector4(0.2F, 0.2F, 0.2F, 0.5F);
				if (selected)
					fillColor = MakeVector4(0.7F, 0.7F, 0.7F, 1) * 0.9F;
				else if (item.hover)
					fillColor = MakeVector4(0.4F, 0.4F, 0.4F, 1) * 0.7F;

				renderer->SetColorAlphaPremultiplied(fillColor);
				renderer->DrawImage(nullptr, item.rect);

				renderer->SetColorAlphaPremultiplied(fillColor * 0.8F);
				renderer->DrawOutlinedRect(item.rect.GetMinX(), item.rect.GetMinY(),
										   item.rect.GetMaxX(), item.rect.GetMaxY());

				if (item.type == MenuItemType::Spawn || item.type == MenuItemType::Close) {
					Vector2 size = font.Measure(item.text);
					Vector2 pos = item.rect.min;
					pos.x += (item.rect.GetWidth() - size.x) * 0.5F;
					pos.y += (item.rect.GetHeight() - size.y) * 0.5F;

					if (item.type == MenuItemType::Close) {
						font.DrawShadow(item.text, pos, 1.0F, color, shadowColor);

						// draw hotkey hint
						std::string hotKeyText = _Tr("Client", "[Esc]");
						Vector2 hotKeySize = font.Measure(hotKeyText);
						Vector2 hotKeyPos = {item.rect.GetMinX() - hotKeySize.x - 5.0F, pos.y};
						font.DrawShadow(hotKeyText, hotKeyPos, 1.0F, hotkeyColor, shadowColor);
					} else {
						Vector2 padPos = item.rect.min + MakeVector2(8.0F, 8.0F);
						Vector2 padSize = MakeVector2(item.rect.GetWidth() - 16.0F,
													  item.rect.GetHeight() - 16.0F);
						Vector2 txtSize = font.Measure(item.text);
						Vector2 txtPos = {padPos.x, padPos.y + (padSize.y - txtSize.y) * 0.5F};
						font.DrawShadow(item.text, txtPos, 1.0F, color, shadowColor);

						// draw hotkey hint
						std::string hotKeyText = _Tr("Client", "[1, 2, 3]");
						Vector2 hotKeySize = font.Measure(hotKeyText);
						Vector2 hotKeyPos = {padPos.x + padSize.x - hotKeySize.x,
											 padPos.y + (padSize.y - hotKeySize.y) * 0.5F};
						font.DrawShadow(hotKeyText, hotKeyPos, 1.0F, hotkeyColor, shadowColor);
					}
				} else {
					std::string str = item.text;
					if (item.type == MenuItemType::Team)
						str = host->GetTeamName(item.team);
					else if (item.type == MenuItemType::TeamPage)
						str = Format("{0}/{1} >", teamPage + 1, GetNumTeamPages());

					// Reserve room for the hotkey hint, then shorten the label if it
					// still doesn't fit: the columns get narrower on small screens.
					std::string hint;
					float hintWidth = 0.0F;
					if (index > 0) {
						hint = Format("[{0}]", index);
						hintWidth = font.Measure(hint).x + 5.0F;
					}

					// The two teams of State Data are drawn as they always were; any
					// others get their colour, and a name that may need cutting.
					const bool isBaseTeams = numTeams == 2 && str.size() <= 10;
					float textLeft = 5.0F;
					if (item.type == MenuItemType::Team && numTeams != 2) {
						Vector3 teamColor = host->GetTeamColor(item.team);
						renderer->SetColorAlphaPremultiplied(
						  MakeVector4(teamColor.x, teamColor.y, teamColor.z, 1.0F));
						renderer->DrawFilledRect(item.rect.GetMinX(), item.rect.GetMinY(),
												 item.rect.GetMinX() + 4.0F, item.rect.GetMaxY());
						textLeft += 4.0F;
					}
					if (!isBaseTeams)
						str = FitText(font, str, item.rect.GetWidth() - textLeft - 5.0F - hintWidth);

					Vector2 size = font.Measure(str);
					Vector2 pos = item.rect.min;
					pos.x += textLeft;
					pos.y += (item.rect.GetHeight() - size.y) * 0.5F;
					font.DrawShadow(str, pos, 1.0F, color, shadowColor);

					// draw hotkey hint
					if (index > 0) {
						pos.x = (item.rect.GetMaxX() - 5.0F) - font.Measure(hint).x;
						font.DrawShadow(hint, pos, 1.0F, hotkeyColor, shadowColor);
					}
				}
			}

			// draw cursor
			cursor.Draw();
		}

		void LimboMenu::DrawPlayerPreview() {
			const int team = host->GetSelectedTeam();
			// Nothing to show while spectating, or when the screen is too narrow.
			if (!cachedLayout.hasPreview || team == kSpectatorTeam)
				return;

			const AABB2& r = cachedLayout.previewRect;

			renderer->SetColorAlphaPremultiplied(MakeVector4(0.0F, 0.0F, 0.0F, 0.3F));
			renderer->DrawFilledRect(r.GetMinX(), r.GetMinY(), r.GetMaxX(), r.GetMaxY());
			renderer->SetColorAlphaPremultiplied(MakeVector4(0.16F, 0.16F, 0.16F, 0.4F));
			renderer->DrawOutlinedRect(r.GetMinX(), r.GetMinY(), r.GetMaxX(), r.GetMaxY());

			const WeaponType weapon = host->GetSelectedWeapon();

			// How far above the horizontal the barrel points. If the weapon comes out
			// pointing down instead of up, flip the sign.
			const float weaponRoll = kQuarterPi;

			// A slow sway keeps the models from looking flat.
			const float sway = std::sin(host->GetTime() * 1.2F);

			// The weapon runs along the frame's diagonal, and the head sits in the
			// lower corner that leaves free.
			{
				const std::string path = host->GetPlayerHeadModelPath(team, weapon);
				Handle<client::IModel> model = renderer->RegisterModel(path.c_str());

				client::ModelOverlayParam param;
				param.customColor = host->GetTeamColor(team);

				// Scale so that the model's bounding sphere fills its corner of the frame.
				const AABB3 bounds = model->GetBoundingBox();
				const float diagonal = std::max((bounds.max - bounds.min).GetLength(), 20.0F);
				const float scale = r.GetHeight() * 0.75F / diagonal;

				const Vector3 boundsCenter = (bounds.min + bounds.max) * 0.5F;
				const Vector2 center = Mix(r.min, r.max, 0.76F);

				param.matrix =
				  Matrix4::Translate(center.x, 0.0F, center.y) *
				  Matrix4::Scale(scale) *
				  Matrix4::Rotate(MakeVector3(1, 0, 0), DEG2RAD(10.0F)) *
				  Matrix4::Rotate(MakeVector3(0, 0, 1), sway * 0.6F) *
				  Matrix4::Translate(-boundsCenter);
				renderer->DrawModelOverlay(*model, param);
			}

			{
				Handle<client::IModel> model = renderer->RegisterModel(WeaponModelPathOf(weapon));

				client::ModelOverlayParam param;

				// The barrel runs along the model's Y axis: it is first turned sideways,
				// then rolled in the screen plane to point up at `weaponRoll`.
				const AABB3 bounds = model->GetBoundingBox();
				const Vector3 size = bounds.max - bounds.min;
				const float length = std::max(std::max(size.x, size.y), 1.0F);
				const float height = std::max(size.z, 1.0F);

				// Size of the rolled weapon on screen, per unit of scale.
				const float extentX = length * std::cos(weaponRoll) + height * std::sin(weaponRoll);
				const float extentY = length * std::sin(weaponRoll) + height * std::cos(weaponRoll);
				const float scale = std::min(r.GetWidth() * 0.9F / extentX, r.GetHeight() * 0.9F / extentY);

				const Vector3 boundsCenter = (bounds.min + bounds.max) * 0.5F;
				const Vector2 center = Mix(r.min, r.max, 0.5F);

				// If the barrel points the wrong way round, flip the sign of this angle.
				const float sideYaw = -kHalfPi;

				param.matrix =
				  Matrix4::Translate(center.x, 0.0F, center.y) *
				  Matrix4::Scale(scale) *
				  Matrix4::Rotate(MakeVector3(1, 0, 0), DEG2RAD(10.0F)) *
				  Matrix4::Rotate(MakeVector3(0, 1, 0), weaponRoll) *
				  Matrix4::Rotate(MakeVector3(0, 0, 1), sideYaw + sway * 0.3F) *
				  Matrix4::Translate(-boundsCenter);
				renderer->DrawModelOverlay(*model, param);
			}
		}

		void LimboMenu::Update(float dt) {
			if (!isActive)
				return;

			// The teams on offer change when a Teams packet comes with the menu open.
			if (std::max(host->GetNumTeams(), 1) != numTeams)
				BuildItems();

			// Hit-testing has to see the rects and visibility this frame will draw.
			EnsureLayout();
			UpdateItemVisibility();
			UpdateHover();
		}

		void LimboMenu::UpdateHover() {
			for (MenuItem& item : items)
				item.hover = false;

			int hoveredIndex = MenuButtonAt(cursor.GetPosition());
			if (hoveredIndex < 0) {
				prevSelectedItem = -1;
				return;
			}

			items[hoveredIndex].hover = true;
			if (hoveredIndex != prevSelectedItem) {
				host->PlayHoverSound();
				prevSelectedItem = hoveredIndex;
			}
		}

		void LimboMenu::MouseEvent(float x, float y) {
			if (isActive)
				cursor.SetPosition(MakeVector2(x, y));
		}

		int LimboMenu::MenuButtonAt(const Vector2& p) const {
			for (size_t i = 0; i < items.size(); i++) {
				const MenuItem& item = items[i];
				if (!item.visible)
					continue;
				if (item.rect && p) // half-open, as everywhere else in the UI
					return static_cast<int>(i);
			}
			return -1;
		}

		void LimboMenu::HandleMenuItemSelection(const MenuItem& item) {
			switch (item.type) {
				case MenuItemType::Team:
					host->OnTeamSelected(item.team);
					break;
				case MenuItemType::TeamPage:
					teamPage = (teamPage + 1) % GetNumTeamPages();
					RecalculateItemRects();
					break;
				case MenuItemType::TeamSpectator:
					host->OnTeamSelected(kSpectatorTeam);
					break;
				case MenuItemType::WeaponRifle:
					host->OnWeaponSelected(RIFLE_WEAPON);
					break;
				case MenuItemType::WeaponSMG:
					host->OnWeaponSelected(SMG_WEAPON);
					break;
				case MenuItemType::WeaponShotgun:
					host->OnWeaponSelected(SHOTGUN_WEAPON);
					break;
				case MenuItemType::Spawn:
					host->OnSpawnPressed();
					break;
				case MenuItemType::Close:
					host->OnClosePressed();
					break;
			}
		}

	} // namespace gui
} // namespace spades
