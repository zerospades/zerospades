/*
 Copyright (c) 2013 yvt
 based on code of pysnip (c) Mathias Kaerlev 2011-2012.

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

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <limits>

#include "Client.h"
#include <Gui/TrainingHost.h>
#include <Training/StoreCatalog.h>
#include <Training/WeaponTiers.h>
#include <ScriptBindings/WeaponDress.h>
#include "Fonts.h"
#include <Core/FileManager.h>
#include <Core/IStream.h>
#include <Core/Settings.h>
#include <Core/Strings.h>
#include <Core/VoxelModel.h>

#include "IAudioChunk.h"
#include "IAudioDevice.h"

#include "CenterMessageView.h"
#include "ChatWindow.h"
#include "ClientPlayer.h"
#include "ClientUI.h"
#include "HurtRingView.h"
#include "LimboView.h"
#include "MapView.h"
#include "PaletteView.h"
#include "PieMenuView.h"
#include "ScoreboardView.h"
#include "TCProgressView.h"
#include "Teamplay.h"

#include "BloodMarks.h"
#include <Gui/UI/Components/SoftwareCursor.h>
#include <Gui/UI/Components/LimboMenu.h>
#include "Corpse.h"
#include "CTFGameMode.h"
#include "SmokeSpriteEntity.h"

#include "GameMap.h"
#include "Weapon.h"
#include "World.h"

#include "NetClient.h"

DEFINE_SPADES_SETTING(cg_chatBeep, "1");
DEFINE_SPADES_SETTING(cg_alerts, "1");
DEFINE_SPADES_SETTING(cg_alertSounds, "1");
DEFINE_SPADES_SETTING(cg_serverAlert, "1");
DEFINE_SPADES_SETTING(cg_skipDeadPlayersWhenDead, "0");
DEFINE_SPADES_SETTING(cg_ignorePrivateMessages, "0");
DEFINE_SPADES_SETTING(cg_ignoreChatMessages, "0");

SPADES_SETTING(cg_playerName);
SPADES_SETTING(cg_centerMessageSmallFont);
SPADES_SETTING(cg_damageIndicators);

namespace spades {
	extern std::string g_pendingServerName;
	extern std::string g_pendingGameMode;

	namespace client {

		Client::Client(Handle<IRenderer> r, Handle<IAudioDevice> audioDev,
					   const ServerAddress& host, Handle<FontManager> fontManager,
					   const std::string& demoPath)
			: activeNet(nullptr),
			  demoFilePath(demoPath),
			  playerName(StripNewlines(cg_playerName.operator std::string()).substr(0, 15)),
			  logStream(nullptr),
			  hostname(host),
			  renderer(r),
			  audioDevice(audioDev),

			  time(0.0F),
			  readyToClose(false),

			  worldSubFrame(0.0F),
			  frameToRendererInit(5),
			  timeSinceInit(0.0F),
			  aimingDownSight(false),
			  hasLastTool(false),
			  lastPosSentTime(0.0F),
			  lastOriSentTime(0.0F),
			  lastAliveTime(0.0F),
			  lastRespawnCount(0),
			  lastHitWasScoped(false),
			  lastHitWasAirborne(false),
			  damageTaken(0),
			  lastScore(0),
			  curKills(0),
			  curDeaths(0),
			  curStreak(0),
			  bestStreak(0),
			  meleeKills(0),
			  grenadeKills(0),
			  placedBlocks(0),
			  reloadKeyPressed(false),
			  localFireVibrationTime(-1.0F),
			  grenadeVibration(0.0F),
			  grenadeVibrationSlow(0.0F),
			  scoreboardVisible(false),
			  netgraphVisible(false),
			  hudVisible(true),
			  isChristmasOn(false),
			  lastSnowDropTime(0.0F),
			  hotBarIconState(0.0F),
			  hitFeedbackIconState(0.0F),
			  hitFeedbackFriendly(false),
			  debugHitTestZoomState(0.0F),
			  debugHitTestZoom(false),
			  spectatorZoomState(0.0F),
			  spectatorZoom(false),
			  focalLength(20.0F),
			  targetFocalLength(20.0F),
			  autoFocusEnabled(true),
			  followedPlayerId(0),
			  inGameLimbo(false),
			  fontManager(fontManager),
			  alertDisappearTime(-10000.0F),
			  lastLocalCorpse(nullptr),
			  nextMapShotIndex(0),
			  staffSpectating(false),
			  spectatorPlayerNames(true),
			  teamOverlayHeld(false),
			  teamOverlayAlpha(0.0F) {
			SPADES_MARK_FUNCTION();
			SPLog("Initializing...");

			renderer->SetFogColor(MakeVector3(0, 0, 0));
			renderer->SetFogDistance(128.0F);

			auto* chatFont = &fontManager->GetGuiFont();
			auto* centerFont = cg_centerMessageSmallFont ? &fontManager->GetMediumFont() : &fontManager->GetLargeFont();

			chatWindow = stmp::make_unique<ChatWindow>(this, chatFont, false);
			killfeedWindow = stmp::make_unique<ChatWindow>(this, chatFont, true);

			hurtRingView = stmp::make_unique<HurtRingView>(this);
			centerMessageView = stmp::make_unique<CenterMessageView>(this, centerFont);
			mapView = stmp::make_unique<MapView>(this, false);
			largeMapView = stmp::make_unique<MapView>(this, true);
			scoreboard = stmp::make_unique<ScoreboardView>(this);
			limbo = stmp::make_unique<LimboView>();
			paletteView = stmp::make_unique<PaletteView>(this);
			pieMenuView = stmp::make_unique<PieMenuView>(this, chatFont,
				&fontManager->GetHeadingFont());
			tcView = stmp::make_unique<TCProgressView>(*this);
			cursor = stmp::make_unique<gui::SoftwareCursor>(*renderer);

			// Create LimboMenu host adapter
			class ClientLimboHost : public gui::ILimboMenuHost {
				Client* client;
			public:
				explicit ClientLimboHost(Client* c) : client(c) {}
				void PlayHoverSound() override { client->PlayHoverSound(); }
				void PlaySelectSound() override { client->PlaySelectSound(); }
				void OnTeamSelected(int team) override { client->OnTeamSelected(team); }
				void OnWeaponSelected(WeaponType weapon) override { client->OnWeaponSelected(weapon); }
				void OnSpawnPressed() override { client->OnSpawnPressed(); }
				void OnClosePressed() override { client->OnClosePressed(); }
				int GetSelectedTeam() override { return client->LimboTeam(); }
				WeaponType GetSelectedWeapon() override { return client->limbo->GetSelectedWeapon(); }
				std::string GetTeamName(int teamId) override {
					if (teamId == 2)
						return _Tr("Client", "Spectator");
					if (teamId >= 0 && teamId < 2 && client->GetWorld())
						return client->GetWorld()->GetTeamName(teamId);
					return teamId == 0 ? "Team 1" : (teamId == 1 ? "Team 2" : "");
				}
				Vector3 GetTeamColor(int teamId) override {
					World* world = client->GetWorld();
					if (!world || teamId < 0 || teamId > 1)
						return MakeVector3(1, 1, 1);
					return ConvertColorRGB(world->GetTeamColor(teamId));
				}
				std::string GetPlayerHeadModelPath(int teamId, WeaponType weapon) override {
					// Same choice as ClientPlayer: the hat replaces the head, zombie or not.
					if (client->isChristmasOn)
						return "Models/Player/XmasHat.kv6";

					// A team is zombie by name; IsTeamZombie also rejects spectators.
					World* world = client->GetWorld();
					const bool zombie = world && world->IsTeamZombie(teamId);

					const char* name = "Rifle";
					if (weapon == SMG_WEAPON)
						name = "SMG";
					else if (weapon == SHOTGUN_WEAPON)
						name = "Shotgun";
					return ClientPlayer::GetModelPath(zombie, name) + "Head.kv6";
				}
				bool HasLocalPlayer() override { return client->HasLocalPlayer(); }
				float GetTime() const override { return client->GetTime(); }
			};

			auto hostAdapter = Handle<ClientLimboHost>::New(this);
			limboMenu = stmp::make_unique<gui::LimboMenu>(
				Handle<gui::ILimboMenuHost>(hostAdapter.GetPointerOrNull()), *renderer,
				*fontManager, *cursor);
			teamplay = stmp::make_unique<Teamplay>();
			scriptedUI = Handle<ClientUI>::New(renderer.GetPointerOrNull(),
				audioDev.GetPointerOrNull(), fontManager.GetPointerOrNull(), this);

			renderer->SetGameMap(nullptr);
		}

		void Client::SetWorld(spades::client::World* w) {
			SPADES_MARK_FUNCTION();

			if (world.get() == w)
				return;

			scriptedUI->CloseUI();

			// A held menu belongs to the world it opened in: its aim and its target
			// mean nothing in the next one.
			if (pieMenuView)
				pieMenuView->Close();

			RemoveAllLocalEntities();

			lastHealth = 100;
			damageTaken = 0;
			lastHurtTime = -100.0F;
			lastHealTime = -100.0F;
			lastHitTime = -100.0F;
			lastHitWasScoped = false;
			lastHitWasAirborne = false;
			hurtRingView->ClearAll();
			killStreaks.clear();

			// Marks and pings do not survive a map change. The Config belongs to the
			// connection, so its bitmask and north carry into the new world.
			teamplay->ClearTransientState();
			teamOverlayHeld = false;
			teamOverlayAlpha = 0.0F;

			// reset on new map
			placedBlocks = 0;

			// In demo replay, every seek calls SetWorld via ResetWorldForReplay;
			// preserve the staff/ESP toggle across seeks.
			if (!IsDemoMode())
				staffSpectating = false;
			aimingDownSight = false;
			reloadKeyPressed = false;
			scoreboardVisible = false;
			debugHitTestZoom = false;
			spectatorZoom = false;
			largeMapView->SetZoom(false);

			clientPlayers.clear();
			missingClientPlayers.clear();

			if (world) {
				world->SetListener(nullptr);
				renderer->SetGameMap(nullptr);
				audioDevice->SetGameMap(nullptr);
				world = nullptr;
				map = nullptr;
			}
			world.reset(w);
			if (world) {
				SPLog("World set");

				// initialize player view objects
				auto slots = world->GetNumPlayerSlots();
				clientPlayers.resize(slots);
				for (size_t i = 0; i < slots; i++) {
					auto p = world->GetPlayer(static_cast<unsigned int>(i));
					if (p)
						clientPlayers[i] = Handle<ClientPlayer>::New(*p, *this);
					else
						clientPlayers[i] = nullptr;
				}

				world->SetListener(this);
				map = world->GetMap();
				renderer->SetGameMap(map);
				audioDevice->SetGameMap(map.GetPointerOrNull());
				NetLog("------ World Loaded ------");
			} else {
				SPLog("World removed");
				NetLog("------ World Unloaded ------");
			}

			limbo->SetSelectedTeam(2);
			limbo->SetSelectedWeapon(RIFLE_WEAPON);
			limboTeamChosen = false;
			inGameLimbo = false;
			limboMenu->Close();

			worldSubFrame = 0.0F;
			worldSetTime = time;
		}

		Client::ViewState Client::SaveViewState() const {
			ViewState s;
			s.followEnabled = followCameraState.enabled;
			s.followFirstPerson = followCameraState.firstPerson;
			s.followedPlayerId = followedPlayerId;
			s.freePosition = freeCameraState.position;
			s.freeVelocity = freeCameraState.velocity;
			s.yaw = followAndFreeCameraState.yaw;
			s.pitch = followAndFreeCameraState.pitch;
			s.worldSetTime = worldSetTime;
			return s;
		}

		void Client::RestoreViewState(const ViewState& s) {
			followCameraState.enabled = s.followEnabled;
			followCameraState.firstPerson = s.followFirstPerson;
			followedPlayerId = s.followedPlayerId;
			freeCameraState.position = s.freePosition;
			freeCameraState.velocity = s.freeVelocity;
			followAndFreeCameraState.yaw = s.yaw;
			followAndFreeCameraState.pitch = s.pitch;
			worldSetTime = s.worldSetTime;
		}

		void Client::ReloadDemo() {
			if (!IsDemoMode() || demoFilePath.empty())
				return;

			SetWorld(nullptr);
			demoNet.reset();

			demoNet = stmp::make_unique<DemoNetClient>(this);
			if (!demoNet->OpenDemo(demoFilePath))
				SPRaise("Failed to reload demo file: %s", demoFilePath.c_str());
			activeNet = demoNet.get();
		}

		Client::~Client() {
			SPADES_MARK_FUNCTION();

			NetLog("Disconnecting");

			if (logStream) {
				SPLog("Closing netlog");
				logStream.reset();
			}

			if (net) {
				SPLog("Disconnecting");
				net->Disconnect();
				net.reset();
			}

			if (demoNet) {
				SPLog("Closing demo playback");
				demoNet.reset();
			}

			SPLog("Disconnected");

			RemoveAllLocalEntities();
			bloodMarks.reset();

			renderer->SetGameMap(nullptr);
			audioDevice->SetGameMap(nullptr);

			clientPlayers.clear();
			missingClientPlayers.clear();

			scriptedUI->ClientDestroyed();
			tcView.reset();
			limbo.reset();
			scoreboard.reset();
			mapView.reset();
			largeMapView.reset();
			chatWindow.reset();
			killfeedWindow.reset();
			paletteView.reset();
			centerMessageView.reset();
			hurtRingView.reset();
			world.reset();
		}

		/** Initiate an initialization which likely to take some time */
		void Client::DoInit() {
			renderer->Init();

			// load images
			SmokeSpriteEntity::Preload(renderer.GetPointerOrNull());

			renderer->RegisterImage("Gfx/Bullet/7.62mm.png");
			renderer->RegisterImage("Gfx/Bullet/9mm.png");
			renderer->RegisterImage("Gfx/Bullet/12gauge.png");
			renderer->RegisterImage("Gfx/UI/Pause.png");
			renderer->RegisterImage("Gfx/UI/Play.png");
			renderer->RegisterImage("Gfx/Hotbar/Block.png");
			renderer->RegisterImage("Gfx/Hotbar/Grenade.png");
			renderer->RegisterImage("Gfx/Hotbar/Spade.png");
			renderer->RegisterImage("Gfx/Hotbar/Rifle.png");
			renderer->RegisterImage("Gfx/Hotbar/SMG.png");
			renderer->RegisterImage("Gfx/Hotbar/Shotgun.png");
			renderer->RegisterImage("Gfx/Killfeed/a-Rifle.png");
			renderer->RegisterImage("Gfx/Killfeed/b-SMG.png");
			renderer->RegisterImage("Gfx/Killfeed/c-Shotgun.png");
			renderer->RegisterImage("Gfx/Killfeed/d-Headshot.png");
			renderer->RegisterImage("Gfx/Killfeed/e-Melee.png");
			renderer->RegisterImage("Gfx/Killfeed/f-Grenade.png");
			renderer->RegisterImage("Gfx/Killfeed/g-Falling.png");
			renderer->RegisterImage("Gfx/Killfeed/h-Teamchange.png");
			renderer->RegisterImage("Gfx/Killfeed/i-Classchange.png");
			renderer->RegisterImage("Gfx/Killfeed/j-Airborne.png");
			renderer->RegisterImage("Gfx/Killfeed/k-Noscope.png");
			renderer->RegisterImage("Gfx/Killfeed/l-Domination.png");
			renderer->RegisterImage("Gfx/Killfeed/m-Revenge.png");
			renderer->RegisterImage("Gfx/Ball.png");
			renderer->RegisterImage("Gfx/HurtRing.png");
			renderer->RegisterImage("Gfx/HurtSprite.png");
			renderer->RegisterImage("Gfx/Glare.png");
			renderer->RegisterImage("Gfx/SightReflex.png");
			renderer->RegisterImage("Gfx/Spotlight.jpg");
			renderer->RegisterImage("Textures/Fluid.png");
			renderer->RegisterImage("Textures/WaterExpl.png");

			// load sounds
			LoadKillSounds();

			audioDevice->RegisterSound("Sounds/Feedback/CTF/EnemyCaptured.opus");
			audioDevice->RegisterSound("Sounds/Feedback/CTF/PickedUp.opus");
			audioDevice->RegisterSound("Sounds/Feedback/CTF/YourTeamCaptured.opus");
			audioDevice->RegisterSound("Sounds/Feedback/TC/EnemyCaptured.opus");
			audioDevice->RegisterSound("Sounds/Feedback/TC/YourTeamCaptured.opus");
			audioDevice->RegisterSound("Sounds/Feedback/Alert.opus");
			audioDevice->RegisterSound("Sounds/Feedback/Beep1.opus");
			audioDevice->RegisterSound("Sounds/Feedback/Beep2.opus");
			audioDevice->RegisterSound("Sounds/Feedback/Chat.opus");
			audioDevice->RegisterSound("Sounds/Feedback/HeadshotFeedback.opus");
			audioDevice->RegisterSound("Sounds/Feedback/HitFeedback.opus");
			audioDevice->RegisterSound("Sounds/Feedback/Lose.opus");
			audioDevice->RegisterSound("Sounds/Feedback/Win.opus");
			audioDevice->RegisterSound("Sounds/Misc/BlockBounce.opus");
			audioDevice->RegisterSound("Sounds/Misc/BlockDestroy.opus");
			audioDevice->RegisterSound("Sounds/Misc/BlockFall.opus");
			audioDevice->RegisterSound("Sounds/Misc/CloseMap.opus");
			audioDevice->RegisterSound("Sounds/Misc/OpenMap.opus");
			audioDevice->RegisterSound("Sounds/Misc/SwitchMapZoom.opus");
			audioDevice->RegisterSound("Sounds/Player/Death.opus");
			audioDevice->RegisterSound("Sounds/Player/FallHurt.opus");
			audioDevice->RegisterSound("Sounds/Player/Flashlight.opus");
			audioDevice->RegisterSound("Sounds/Player/Footstep1.opus");
			audioDevice->RegisterSound("Sounds/Player/Footstep2.opus");
			audioDevice->RegisterSound("Sounds/Player/Footstep3.opus");
			audioDevice->RegisterSound("Sounds/Player/Footstep4.opus");
			audioDevice->RegisterSound("Sounds/Player/Jump.opus");
			audioDevice->RegisterSound("Sounds/Player/Land.opus");
			audioDevice->RegisterSound("Sounds/Player/Run1.opus");
			audioDevice->RegisterSound("Sounds/Player/Run2.opus");
			audioDevice->RegisterSound("Sounds/Player/Run3.opus");
			audioDevice->RegisterSound("Sounds/Player/Run4.opus");
			audioDevice->RegisterSound("Sounds/Player/Run5.opus");
			audioDevice->RegisterSound("Sounds/Player/Run6.opus");
			audioDevice->RegisterSound("Sounds/Player/Wade1.opus");
			audioDevice->RegisterSound("Sounds/Player/Wade2.opus");
			audioDevice->RegisterSound("Sounds/Player/Wade3.opus");
			audioDevice->RegisterSound("Sounds/Player/Wade4.opus");
			audioDevice->RegisterSound("Sounds/Player/WaterJump.opus");
			audioDevice->RegisterSound("Sounds/Player/WaterLand.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Block/Build.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Block/RaiseLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/Bounce.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/Debris.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/DropWater.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/Explode1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/Explode2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/ExplodeFar.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/ExplodeFarStereo.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/ExplodeStereo1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/ExplodeStereo2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/Fire.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/RaiseLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/Throw.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/WaterExplode.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/WaterExplodeFar.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Grenade/WaterExplodeStereo.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/Block.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/Flesh1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/Flesh2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/Flesh3.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/FleshLocal1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/FleshLocal2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/FleshLocal3.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/FleshLocal4.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/Ricochet1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/Ricochet2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/Ricochet3.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/Ricochet4.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/Water1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/Water2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/Water3.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Impacts/Water4.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/Fire1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/Fire2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/Fire3.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/FireFar.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/FireLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/FireStereo.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/RaiseLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/Reload.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/ReloadLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/ShellDrop1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/ShellDrop2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/ShellWater.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/V2AmbienceLarge.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Rifle/V2AmbienceSmall.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Shotgun/Cock.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Shotgun/CockLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Shotgun/Fire.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Shotgun/FireFar.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Shotgun/FireLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Shotgun/FireStereo.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Shotgun/RaiseLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Shotgun/Reload.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Shotgun/ReloadLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Shotgun/V2AmbienceLarge.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Shotgun/V2AmbienceSmall.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/FireFar.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/FireStereo.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/RaiseLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/Reload.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/ReloadLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/ShellDrop1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/ShellDrop2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/ShellWater.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2AmbienceLarge1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2AmbienceLarge2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2AmbienceLarge2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2AmbienceLarge3.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2AmbienceLarge4.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2AmbienceSmall1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2AmbienceSmall2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2AmbienceSmall2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2AmbienceSmall3.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2AmbienceSmall4.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2Local1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2Local2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2Local3.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2Local4.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2Third1.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2Third2.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2Third3.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SMG/V2Third4.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Spade/HitBlock.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Spade/HitPlayer.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Spade/Miss.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Spade/RaiseLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/AimDownSightLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/DryFire.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Restock.opus");
			audioDevice->RegisterSound("Sounds/Weapons/RestockLocal.opus");
			audioDevice->RegisterSound("Sounds/Weapons/Switch.opus");
			audioDevice->RegisterSound("Sounds/Weapons/SwitchLocal.opus");

			// init blood marks
			bloodMarks = stmp::make_unique<BloodMarks>(*this);

			// create block cursor model
			{
				auto voxel = Handle<VoxelModel>::New(1, 1, 1);
				voxel->SetOrigin(MakeVector3(0.0F, 0.0F, 0.0F));
				voxel->SetSolid(0, 0, 0, 0);
				blockCursorModel = renderer->CreateModel(*voxel);
			}

			// load models
			renderer->RegisterModel("Models/MapObjects/CheckPoint.kv6");
			renderer->RegisterModel("Models/MapObjects/Intel.kv6");
			renderer->RegisterModel("Models/Player/Rifle/Arm.kv6");
			renderer->RegisterModel("Models/Player/Rifle/ArmRight.kv6");
			renderer->RegisterModel("Models/Player/Rifle/Arms.kv6");
			renderer->RegisterModel("Models/Player/Rifle/Leg.kv6");
			renderer->RegisterModel("Models/Player/Rifle/LegCrouch.kv6");
			renderer->RegisterModel("Models/Player/Rifle/LegRight.kv6");
			renderer->RegisterModel("Models/Player/Rifle/LegRightCrouch.kv6");
			renderer->RegisterModel("Models/Player/Rifle/Torso.kv6");
			renderer->RegisterModel("Models/Player/Rifle/TorsoCrouch.kv6");
			renderer->RegisterModel("Models/Player/Rifle/Dead.kv6");
			renderer->RegisterModel("Models/Player/Rifle/Head.kv6");
			renderer->RegisterModel("Models/Player/Rifle/UpperArm.kv6");
			renderer->RegisterModel("Models/Player/Rifle/UpperArmRight.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/Arm.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/ArmRight.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/Arms.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/Dead.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/Head.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/Leg.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/LegCrouch.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/LegRight.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/LegRightCrouch.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/Torso.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/TorsoCrouch.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/UpperArm.kv6");
			renderer->RegisterModel("Models/Player/Shotgun/UpperArmRight.kv6");
			renderer->RegisterModel("Models/Player/SMG/Arm.kv6");
			renderer->RegisterModel("Models/Player/SMG/ArmRight.kv6");
			renderer->RegisterModel("Models/Player/SMG/Arms.kv6");
			renderer->RegisterModel("Models/Player/SMG/Dead.kv6");
			renderer->RegisterModel("Models/Player/SMG/Head.kv6");
			renderer->RegisterModel("Models/Player/SMG/Leg.kv6");
			renderer->RegisterModel("Models/Player/SMG/LegCrouch.kv6");
			renderer->RegisterModel("Models/Player/SMG/LegRight.kv6");
			renderer->RegisterModel("Models/Player/SMG/LegRightCrouch.kv6");
			renderer->RegisterModel("Models/Player/SMG/Torso.kv6");
			renderer->RegisterModel("Models/Player/SMG/TorsoCrouch.kv6");
			renderer->RegisterModel("Models/Player/SMG/UpperArm.kv6");
			renderer->RegisterModel("Models/Player/SMG/UpperArmRight.kv6");
			renderer->RegisterModel("Models/Player/Zombie/Arm.kv6");
			renderer->RegisterModel("Models/Player/Zombie/ArmRight.kv6");
			renderer->RegisterModel("Models/Player/Zombie/Arms.kv6");
			renderer->RegisterModel("Models/Player/Zombie/Dead.kv6");
			renderer->RegisterModel("Models/Player/Zombie/Head.kv6");
			renderer->RegisterModel("Models/Player/Zombie/Leg.kv6");
			renderer->RegisterModel("Models/Player/Zombie/LegCrouch.kv6");
			renderer->RegisterModel("Models/Player/Zombie/LegRight.kv6");
			renderer->RegisterModel("Models/Player/Zombie/LegRightCrouch.kv6");
			renderer->RegisterModel("Models/Player/Zombie/Torso.kv6");
			renderer->RegisterModel("Models/Player/Zombie/TorsoCrouch.kv6");
			renderer->RegisterModel("Models/Player/Zombie/UpperArm.kv6");
			renderer->RegisterModel("Models/Player/Zombie/UpperArmRight.kv6");
			renderer->RegisterModel("Models/Player/Arm.kv6");
			renderer->RegisterModel("Models/Player/ArmRight.kv6");
			renderer->RegisterModel("Models/Player/Arms.kv6");
			renderer->RegisterModel("Models/Player/Dead.kv6");
			renderer->RegisterModel("Models/Player/Head.kv6");
			renderer->RegisterModel("Models/Player/Leg.kv6");
			renderer->RegisterModel("Models/Player/LegCrouch.kv6");
			renderer->RegisterModel("Models/Player/LegRight.kv6");
			renderer->RegisterModel("Models/Player/LegRightCrouch.kv6");
			renderer->RegisterModel("Models/Player/Torso.kv6");
			renderer->RegisterModel("Models/Player/TorsoCrouch.kv6");
			renderer->RegisterModel("Models/Player/UpperArm.kv6");
			renderer->RegisterModel("Models/Player/UpperArmRight.kv6");
			renderer->RegisterModel("Models/Player/Headlamp.kv6");
			renderer->RegisterModel("Models/Weapons/Spade/Pickaxe.kv6");
			renderer->RegisterModel("Models/Weapons/Spade/Spade.kv6");
			renderer->RegisterModel("Models/Weapons/Block/Block.kv6");
			renderer->RegisterModel("Models/Weapons/Grenade/Grenade.kv6");
			renderer->RegisterModel("Models/Weapons/Rifle/Casing.kv6");
			renderer->RegisterModel("Models/Weapons/Rifle/Magazine.kv6");
			renderer->RegisterModel("Models/Weapons/Rifle/SightFront.kv6");
			renderer->RegisterModel("Models/Weapons/Rifle/SightRear.kv6");
			renderer->RegisterModel("Models/Weapons/Rifle/SightReflex.kv6");
			renderer->RegisterModel("Models/Weapons/Rifle/Weapon.kv6");
			renderer->RegisterModel("Models/Weapons/Rifle/WeaponNoMagazine.kv6");
			renderer->RegisterModel("Models/Weapons/Shotgun/Casing.kv6");
			renderer->RegisterModel("Models/Weapons/Shotgun/Pump.kv6");
			renderer->RegisterModel("Models/Weapons/Shotgun/SightFront.kv6");
			renderer->RegisterModel("Models/Weapons/Shotgun/SightRear.kv6");
			renderer->RegisterModel("Models/Weapons/Shotgun/SightReflex.kv6");
			renderer->RegisterModel("Models/Weapons/Shotgun/Weapon.kv6");
			renderer->RegisterModel("Models/Weapons/Shotgun/WeaponNoPump.kv6");
			renderer->RegisterModel("Models/Weapons/SMG/Casing.kv6");
			renderer->RegisterModel("Models/Weapons/SMG/Magazine.kv6");
			renderer->RegisterModel("Models/Weapons/SMG/SightFrontPin.kv6");
			renderer->RegisterModel("Models/Weapons/SMG/SightFront.kv6");
			renderer->RegisterModel("Models/Weapons/SMG/SightRear.kv6");
			renderer->RegisterModel("Models/Weapons/SMG/SightReflex.kv6");
			renderer->RegisterModel("Models/Weapons/SMG/Weapon.kv6");
			renderer->RegisterModel("Models/Weapons/SMG/WeaponNoMagazine.kv6");
			renderer->RegisterModel("Models/Weapons/Charms/Charm.kv6");
			renderer->RegisterModel("Models/Weapons/Charms/CharmBase.kv6");

			// detect seasonal events & load assets
			time_t t;
			struct tm tm;
			::time(&t);
			tm = *localtime(&t);
			int month = tm.tm_mon + 1;
			int day = tm.tm_mday;
			isChristmasOn = (month == 12 && day >= 20 && day <= 27);
			if (isChristmasOn) {
				renderer->RegisterModel("Models/MapObjects/XmasTree.kv6");
				renderer->RegisterModel("Models/MapObjects/XmasGift.kv6");
				renderer->RegisterModel("Models/Player/XmasHat.kv6");
			}

			std::string fullHostStr = hostname.ToString(false);
			std::string hostStr = hostname.ToString();

			// init mumble link
			if (mumbleLink.Init())
				SPLog("Mumble linked");
			else
				SPLog("Mumble link failed");
			mumbleLink.SetContext(fullHostStr);
			mumbleLink.SetIdentity(playerName);

			// create demo file
			if (!demoFilePath.empty()) {
				SPLog("Starting demo playback: '%s'", demoFilePath.c_str());
				demoNet = stmp::make_unique<DemoNetClient>(this);
				if (!demoNet->OpenDemo(demoFilePath))
					SPRaise("Failed to open demo file: %s", demoFilePath.c_str());
				activeNet = demoNet.get();
			} else {
				SPLog("Started connecting to '%s'", hostStr.c_str());

				// ConnectServer falls back to the raw address when the server is not in
				// the list, and direct connects (autoconnect) leave it empty. In both
				// cases show a readable address instead.
				const std::string& pending = g_pendingServerName;
				bool isAddress = pending.empty() || pending == hostStr || pending == fullHostStr;
				serverName = isAddress ? hostname.GetDisplayName() : pending;
				gameMode = g_pendingGameMode;

				net = stmp::make_unique<NetClient>(this);
				net->Connect(hostname);
				activeNet = net.get();
			}

			// decide log file name
			std::string fn = fullHostStr;
			std::string fn2;
			{
				time_t t;
				struct tm tm;
				::time(&t);
				tm = *localtime(&t);
				char timeBuf[32];
				strftime(timeBuf, sizeof(timeBuf), "%Y%m%d%H%M%S_", &tm);
				fn2 = timeBuf;
			}
			for (size_t i = 0; i < fn.size(); i++) {
				char c = fn[i];
				if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
					fn2 += c;
				else
					fn2 += '_';
			}

			// create log file
			const std::string logFn = "NetLogs/" + fn2 + ".log";
			try {
				logStream = FileManager::OpenForWriting(logFn.c_str());
				SPLog("Netlog started at '%s'", logFn.c_str());
			} catch (const std::exception& ex) {
				SPLog("Failed to open netlog file '%s' (%s)", logFn.c_str(), ex.what());
			}
		}

		void Client::PieMenuReceived(PieMenu menu) {
			// A server sends its menu again once it knows the player's
			// locale. The rings on offer change; the page the wheel opens
			// on does not - the first ring, every time.
			serverPieMenu = std::move(menu);
		}

		bool Client::OpenPieMenu() {
			if (!pieMenuView || !world)
				return false;

			// The client's own rings mark a place only where the server takes pings,
			// which it may allow or refuse at any time.
			const PieMenu& menu =
			  serverPieMenu ? *serverPieMenu : BuiltInPieMenu(teamplay->CanSendPing());

			// The server has said there is no menu here, and the client's own does
			// not come back. Say so instead of swallowing the key.
			if (menu.pies.empty()) {
				ShowAlert(_Tr("Client", "This server does not offer a quick menu."),
						  AlertType::Notice);
				return false;
			}

			auto maybePlayer = world->GetLocalPlayer();
			if (!maybePlayer)
				return false;

			Player& lp = maybePlayer.value();

			// The camera actually drawn, the free one for a spectator: what it looked
			// at as the menu opened is what the context and a slice's tokens
			// describe. The aim has no length limit: enough voxel steps to cross the
			// whole map, and a server that wants a limit applies its own.
			pieMenuAim = PieAim();
			pieMenuAim.origin = lastSceneDef.viewOrigin;
			pieMenuAim.direction = lastSceneDef.viewAxis[2].Normalize();
			const auto& map = world->GetMap();
			GameMap::RayCastResult ray = map->CastRay2(pieMenuAim.origin, pieMenuAim.direction,
													   map->Width() + map->Height() + map->Depth());
			if (ray.hit && !ray.startSolid) {
				pieMenuAim.block = ray.hitBlock;
				pieMenuAim.point = ray.hitPos;
			}
			// The same ray finds the player, met only in front of that block. The
			// weapon ray stops at the fog, so the block it is compared with is the
			// one found above.
			int targetId = -1;
			World::WeaponRayCastResult shot =
			  world->WeaponRayCast(pieMenuAim.origin, pieMenuAim.direction, ViewExcludedPlayerId());
			if (shot.hit && shot.playerId &&
				(!pieMenuAim.point || (shot.hitPos - pieMenuAim.origin).GetSquaredLength() <
										(*pieMenuAim.point - pieMenuAim.origin).GetSquaredLength())) {
				pieMenuAim.point = shot.hitPos;
				targetId = *shot.playerId;
			}

			// A dead player and a spectator, staff spectating included, each have a
			// context of their own whatever they aim at.
			PieContext context = pieMenuAim.block ? PieContextBlock : PieContextSky;
			pieMenuSpectating = IsSpectatingForPieMenu();
			if (pieMenuSpectating) {
				context = PieContextSpectator;
			} else if (!lp.IsAlive()) {
				context = PieContextDead;
			} else if (targetId >= 0) {
				context = lp.IsTeammate(world->GetPlayer(targetId).value()) ? PieContextTeammate
																			 : PieContextEnemy;
			}

			// A context with no pies has no menu, and no other context's rings
			// stand in for it.
			std::vector<Pie> pies = menu.PiesFor(context);
			if (pies.empty())
				return false;

			pieMenuView->Open(std::move(pies), targetId);
			return true;
		}

		bool Client::OpenStoreNearCore() {
			// The store keeps the pie menu's key for itself, but only by
			// the core: the same ground, five blocks around it, and the
			// eye resting on its heart. Anywhere else the rings keep the
			// key.
			if (!GetStoreState().received || !world)
				return false;
			stmp::optional<IGameMode&> mode = world->GetMode();
			if (!mode || mode->ModeType() != IGameMode::m_CTF)
				return false;
			auto& ctf = dynamic_cast<CTFGameMode&>(mode.value());
			const Vector3 core = ctf.GetTeam(0).flagPos;
			auto maybePlayer = world->GetLocalPlayer();
			if (!maybePlayer || !maybePlayer->IsAlive())
				return false;
			Player& lp = maybePlayer.value();
			const Vector3 eye = lp.GetEye();
			const Vector3 front = lp.GetFront();
			const float dx = core.x - eye.x;
			const float dy = core.y - eye.y;
			// Five blocks around on the same ground, and a storey of give
			// either way up.
			if (dx * dx + dy * dy > 25.0F ||
				std::fabs(core.z - eye.z) > 4.0F)
				return false;
			// The eye on the heart: two blocks of slack for a glance from
			// the side, nothing for a look behind.
			const Vector3 heart = core + MakeVector3(0, 0, 0.5F);
			const float along = Vector3::Dot(heart - eye, front);
			if (along <= 0.0F)
				return false;
			const Vector3 off = heart - (eye + front * along);
			if (off.GetSquaredLength() > 4.0F)
				return false;
			if (scriptedUI)
				scriptedUI->OpenStoreWindow();
			return true;
		}

		bool Client::IsSpectatingForPieMenu() {
			auto maybePlayer = world ? world->GetLocalPlayer() : stmp::optional<Player&>();
			return staffSpectating || (maybePlayer && maybePlayer->IsSpectator());
		}

		stmp::optional<int> Client::ViewExcludedPlayerId() {
			// Looking out of someone's eyes, they are not what is aimed at.
			if (IsFirstPerson(GetCameraMode()))
				return GetCameraTargetPlayerId();
			return world->GetLocalPlayerIndex();
		}

		void Client::CommitPieSlice(const PieSlice& slice, int targetPlayerId) {
			SPADES_MARK_FUNCTION();

			if (!net || !world)
				return;

			// A blank slice cannot be chosen; anything else is a chat line, an empty
			// one included. The client reads none of it: servers find a command by
			// its leading /, on either channel.
			if (slice.IsBlank())
				return;
			net->SendChatUTF8(ExpandPieText(slice.text, targetPlayerId, pieMenuAim),
							  slice.global);
		}

		void Client::RunFrame(float dt) {
			SPADES_MARK_FUNCTION();

			// The training course is joined at once, with a rifle (its range and
			// its scope are part of the course): picking a team there is a step
			// with nothing to choose. The course has one team.
			if (!trainingJoined && world && net && !world->GetLocalPlayer() && time > 1.0F &&
			    gui::TrainingHost::Get().IsActive()) {
				trainingJoined = true;
				// The tutorial with a rifle; an aim scenario with the weapon it
				// was started with.
				gui::TrainingHost& host = gui::TrainingHost::Get();
				const int w = host.IsAim() ? host.GetLaunch().weapon : 0;
				net->SendJoin(0, w == 1 ? SMG_WEAPON : w == 2 ? SHOTGUN_WEAPON : RIFLE_WEAPON,
				              playerName, 0);
			}

			fpsCounter.MarkFrame();

			// waiting for renderer initialization
			if (frameToRendererInit > 0) {
				DrawStartupScreen();

				frameToRendererInit--;
				if (frameToRendererInit == 0) {
					DoInit();
				} else {
					return;
				}
			}

			timeSinceInit += std::min(dt, 0.03F);

			// update network or demo playback
			try {
				activeNet->DoEvents(dt);
			} catch (const std::exception& ex) {
				NetClientStatus status = activeNet->GetStatus();
				if (status == NetClientStatusNotConnected) {
					SPLog("Disconnected because of error:\n%s", ex.what());
					NetLog("Disconnected because of error:\n%s", ex.what());
					throw;
				} else {
					SPLog("Exception while processing network packets (ignored):\n%s", ex.what());
				}
			}

			// Repeated seek preview while a seek key is held.
			// Each repeat tick advances demoSeekPendingTime and calls SeekPreview() so the
			// HUD updates smoothly.  The world-replay Seek() is deferred to key release.
			bool isDemoMode = IsDemoMode();
			if (isDemoMode && (demoSeekForwardHeld || demoSeekBackwardHeld)) {
				constexpr float kSeekStep = 5.0F;
				constexpr float kRepeatInterval = 0.35F;
				demoSeekRepeatTimer += dt;
				while (demoSeekRepeatTimer >= kRepeatInterval) {
					demoSeekRepeatTimer -= kRepeatInterval;
					float prev = demoSeekPendingTime;
					float minTime = demoNet->GetBootstrapEndTime();
					float maxTime = demoNet->GetDuration();
					if (demoSeekForwardHeld) {
						demoSeekPendingTime = std::min(maxTime, demoSeekPendingTime + kSeekStep);
						if (demoSeekPendingTime >= maxTime)
							demoSeekForwardHeld = false;
					} else if (demoSeekBackwardHeld) {
						demoSeekPendingTime = std::max(minTime, demoSeekPendingTime - kSeekStep);
						if (demoSeekPendingTime <= minTime)
							demoSeekBackwardHeld = false;
					}
					if (demoSeekPendingTime != prev)
						demoNet->SeekPreview(demoSeekPendingTime);
				}
			}

			// The timeline cursor only exists while the demo is paused.
			if (!IsDemoCursorMode()) {
				demoCursorHasPos = false;
				demoTimelineDragging = false;
			}

			hurtRingView->Update(dt);
			centerMessageView->Update(dt);
			mapView->Update(dt);
			largeMapView->Update(dt);
			paletteView->Update(dt);

			// Close the pie menu if the conditions that let it open no longer hold
			// (started or stopped spectating, entered limbo, opened the console or a
			// scripted UI). Dying is not one of them — the menu stays usable through
			// the respawn wait.
			if (pieMenuView->IsOpen()) {
				// Anything that takes the mouse takes the menu with it — the console
				// included, which swallows the key release that would have closed it.
				// Its context was fixed as it opened, and means nothing once the
				// player has crossed between playing and spectating.
				if (NeedsAbsoluteMouseCoordinate() || !world || !world->GetLocalPlayer() ||
					IsSpectatingForPieMenu() != pieMenuSpectating)
					pieMenuView->Close();
			}
			pieMenuView->Update(dt);

			UpdateDamageIndicators(dt);
			UpdateAutoFocus(dt);

			// The controllers become this frame's input before the physics runs.
			UpdateVR(dt);

			if (world) {
				float gameplayDt = isDemoMode ? dt * demoNet->GetSpeed() : dt;
				UpdateWorld(dt, gameplayDt);
				UpdateTraining(dt);
				mumbleLink.Update(world->GetLocalPlayer().get_pointer());
			} else {
				renderer->SetFogColor(MakeVector3(0, 0, 0));
			}

			// Auto-follow a player for menuless demo replay, before the scene is
			// composed so the follow camera takes effect on the rendered frame.
			if (demoReplayFollowPending)
				UpdateDemoReplayFollow();

			chatWindow->Update(dt);
			killfeedWindow->Update(dt);
			limboMenu->Update(dt);
			// the cursor keeps its own clock so it also animates for overlays that
			// run outside this client, such as the editor menu
			cursor->Update(dt);

			// Auto-open limboMenu when entering limbo state
			if (IsLimboViewActive() && !limboMenu->IsActive())
				limboMenu->Open();

			// The loading screen
			NetClientStatus currentStatus = activeNet->GetStatus();
			if (currentStatus == NetClientStatusReceivingMap) {
				// Apply temporal smoothing on the progress value
				float progress = activeNet->GetMapReceivingProgress();

				if (mapReceivingProgressSmoothed > progress)
					mapReceivingProgressSmoothed = progress;
				else
					mapReceivingProgressSmoothed =
					  Mix(mapReceivingProgressSmoothed, progress, 1.0F - powf(0.05F, dt));
			} else {
				mapReceivingProgressSmoothed = 0.0F;
			}

			// CreateSceneDefinition also can be used for sounds
			SceneDefinition sceneDef = CreateSceneDefinition();
			lastSceneDef = sceneDef;
			UpdateMatrices();

			// Update sounds
			try {
				audioDevice->Respatialize(sceneDef.viewOrigin,
					sceneDef.viewAxis[2], sceneDef.viewAxis[1]);
			} catch (const std::exception& ex) {
				SPLog("Audio subsystem returned error (ignored):\n%s", ex.what());
			}

			// render scene
			Stopwatch drawTimer;
			DrawScene();
			debugDrawSceneMs = std::max(0.0F, static_cast<float>(drawTimer.GetTime() * 1000.0));

			// accumulate net-graph sample at fixed interval
			if (!isDemoMode) {
				const float sampleInterval = 0.1F;
				netGraph.accumTime += dt;
				while (netGraph.accumTime >= sampleInterval) {
					netGraph.accumTime -= sampleInterval;
					NetGraphSample s;
					s.downKbps = static_cast<float>(activeNet->GetDownlinkBps() / 1000.0);
					s.upKbps = static_cast<float>(activeNet->GetUplinkBps() / 1000.0);
					s.pingMs = static_cast<float>(activeNet->GetPing());
					netGraph.Push(s);
				}
			}

			// draw 2d
			drawTimer.Reset();
			Draw2D();
			debugDraw2DMs = std::max(0.0F, static_cast<float>(drawTimer.GetTime() * 1000.0));
			debugFrames.Push(DebugFrameSample(dt * 1000.0F, debugDrawSceneMs + debugDraw2DMs));

			// draw scripted GUI
			scriptedUI->RunFrame(dt);
			if (scriptedUI->WantsClientToBeClosed())
				readyToClose = true;

			time += dt;
		}

		void Client::EnableDemoReplayFollow(const std::string& playerSpec) {
			demoReplayFollowPending = true;
			demoReplayFollowSpec = playerSpec;
		}

		int Client::ResolveDemoPlayer(const std::string& spec) {
			if (!world)
				return -1;

			size_t slots = world->GetNumPlayerSlots();

			if (!spec.empty()) {
				// A purely numeric spec is treated as a player id (slot index).
				bool numeric = true;
				for (char c : spec) {
					if (c < '0' || c > '9') {
						numeric = false;
						break;
					}
				}
				if (numeric) {
					int id = std::atoi(spec.c_str());
					if (id >= 0 && (size_t)id < slots && world->GetPlayer((unsigned int)id))
						return id;
					SPLog("Demo: player id %s not present, using first player", spec.c_str());
				} else {
					for (size_t i = 0; i < slots; i++) {
						auto p = world->GetPlayer((unsigned int)i);
						if (p && p->GetName() == spec)
							return (int)i;
					}
					SPLog("Demo: player named '%s' not found, using first player", spec.c_str());
				}
			}

			// Default / fallback: first player that is on a team (not a spectator),
			// since spectators have no body to watch.
			for (size_t i = 0; i < slots; i++) {
				auto p = world->GetPlayer((unsigned int)i);
				if (p && !p->IsSpectator())
					return (int)i;
			}

			// All occupied slots are spectators; fall back to the first one.
			for (size_t i = 0; i < slots; i++) {
				if (world->GetPlayer((unsigned int)i))
					return (int)i;
			}
			return -1;
		}

		void Client::UpdateDemoReplayFollow() {
			if (!world || !IsDemoMode() || activeNet->GetStatus() != NetClientStatusConnected)
				return;

			// Wait until at least one player exists, then follow it. ResolveDemoPlayer
			// returns -1 while the world has no players, so this stays pending across
			// the first frames of playback without ever blocking.
			int pid = ResolveDemoPlayer(demoReplayFollowSpec);
			if (pid < 0)
				return;

			followedPlayerId = pid;
			followCameraState.enabled = true;
			followCameraState.firstPerson = true;
			demoReplayFollowPending = false;
		}

		bool Client::HasLocalPlayer() {
			return world && world->GetLocalPlayer();
		}

		bool Client::IsLimboViewActive() {
			// In demo mode, never show limbo view - user is spectating
			if (IsDemoMode())
				return false;
			return world && (!world->GetLocalPlayer() || inGameLimbo);
		}

		void Client::CloseLimboView() {
			if (!IsLimboViewActive())
				return;
			inGameLimbo = false;
			limboMenu->Close();
		}

		void Client::ToggleLimboView() {
			if (!world || !world->GetLocalPlayer())
				return;

			inGameLimbo = !inGameLimbo;
			if (inGameLimbo && !limboMenu->IsActive())
				limboMenu->Open();
			else if (!inGameLimbo && limboMenu->IsActive())
				limboMenu->Close();
		}

		void Client::SpawnPressed() {
			// In demo mode, player actions are replayed from the demo file
			if (IsDemoMode())
				return;

			WeaponType weap = limbo->GetSelectedWeapon();
			int team = LimboTeam();
			if (team == 2)
				team = 255;

			stmp::optional<Player&> maybePlayer = world->GetLocalPlayer();
			if (!maybePlayer || maybePlayer->IsSpectator()) { // join
				if (team == 255) {
					// weaponId doesn't matter for spectators, but
					// NetClient doesn't like invalid weapon ID
					weap = WeaponType::RIFLE_WEAPON;
				}
				activeNet->SendJoin(team, weap, playerName, lastScore);
			} else { // localplayer has joined
				Player& p = maybePlayer.value();

				const auto curTeam = p.GetTeamId();
				const auto curWeap = p.GetWeapon().GetWeaponType();

				if (team != curTeam)
					activeNet->SendTeamChange(team);
				if (team != 255 && weap != curWeap)
					activeNet->SendWeaponChange(weap);
			}

			// set loadout
			limbo->SetSelectedTeam(team);
			limbo->SetSelectedWeapon(weap);
			limboTeamChosen = true;
			inGameLimbo = false;
			limboMenu->Close();
		}

		int Client::SmallerTeam() {
			int count[2] = {0, 0};
			if (world) {
				stmp::optional<Player&> local = world->GetLocalPlayer();
				for (size_t i = 0; i < world->GetNumPlayerSlots(); i++) {
					stmp::optional<Player&> p = world->GetPlayer(static_cast<unsigned int>(i));
					if (!p || (local && &p.value() == &local.value()))
						continue;
					const int t = p->GetTeamId();
					if (t == 0 || t == 1)
						count[t]++;
				}
			}
			return count[1] < count[0] ? 1 : 0;
		}

		int Client::LimboTeam() {
			return limboTeamChosen ? limbo->GetSelectedTeam() : SmallerTeam();
		}

		void Client::ShowAlert(const std::string& contents, AlertType type) {
			if (!cg_alerts) {
				chatWindow->AddMessage(ChatWindow::ColoredMessage(contents, MsgColorRed));
				if (type != AlertType::Notice)
					PlayAlertSound();
				return;
			}

			float timeout;
			switch (type) {
				case AlertType::Notice: timeout = 2.5F; break;
				case AlertType::Warning:
				case AlertType::Error: timeout = 3.0F; break;
				default: timeout = 0.0F; break;
			}
			ShowAlert(contents, type, timeout);
		}

		void Client::ShowAlert(const std::string& contents, AlertType type, float timeout, bool quiet) {
			alertType = type;
			alertContents = contents;
			alertDisappearTime = time + timeout;
			alertAppearTime = time;

			if (type != AlertType::Notice && !quiet)
				PlayAlertSound();
		}

		void Client::PlayAlertSound() {
			Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Feedback/Alert.opus");
			AudioParam params;
			params.volume = (float)cg_alertSounds;
			audioDevice->PlayLocal(c.GetPointerOrNull(), params);
		}

		void Client::PlayScreenshotSound() {
			Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Misc/SwitchMapZoom.opus");
			audioDevice->PlayLocal(c.GetPointerOrNull(), AudioParam());
		}

		void Client::PlayHoverSound() {
			Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Feedback/Limbo/Hover.opus");
			audioDevice->PlayLocal(c.GetPointerOrNull(), AudioParam());
		}

		void Client::PlaySelectSound() {
			Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Feedback/Limbo/Select.opus");
			audioDevice->PlayLocal(c.GetPointerOrNull(), AudioParam());
		}

		void Client::OnTeamSelected(int team) {
			limbo->SetSelectedTeam(team);
			limboTeamChosen = true;
		}

		void Client::OnWeaponSelected(WeaponType weapon) {
			limbo->SetSelectedWeapon(weapon);
		}

		void Client::OnSpawnPressed() {
			SpawnPressed();
		}

		void Client::OnClosePressed() {
			CloseLimboView();
		}

		void Client::LoadKillSounds() {
			// list available sounds in the directory
			auto files = FileManager::EnumFiles("Sounds/Feedback/Killstreak");
			for (const auto& file : files) {
				// check extension
				if (file.size() < 5 || file.rfind(".opus") != file.size() - 5)
					continue;

				auto fullPath = "Sounds/Feedback/Killstreak/" + file;

				// register sound
				killSounds.push_back(audioDevice->RegisterSound(fullPath.c_str()));
			}

			int soundsNum = static_cast<int>(killSounds.size());
			if (soundsNum > 0)
				SPLog("Loaded %d killstreak sounds", soundsNum);
		}

		/** Records chat message/game events to the log file. */
		void Client::NetLog(const char* format, ...) {
			char buf[4096];
			va_list va;
			va_start(va, format);
			vsnprintf(buf, sizeof(buf), format, va);
			va_end(va);
			std::string str = buf;

			time_t t;
			struct tm tm;
			::time(&t);
			tm = *localtime(&t);

			char timeBuf[32];
			strftime(timeBuf, sizeof(timeBuf), "%a %b %d %H:%M:%S %Y", &tm);
			std::string timeStr = timeBuf;

			snprintf(buf, sizeof(buf), "%s %s\n", timeStr.c_str(), str.c_str());
			buf[sizeof(buf) - 1] = 0;

			std::string outStr = EscapeControlCharacters(buf);
			printf("%s", outStr.c_str());

			if (logStream)
				logStream->Write(outStr);
		}

#pragma mark - Snapshots

		void Client::TakeMapShot() {
			try {
				std::string name = MapShotPath();
				{
					auto stream = FileManager::OpenForWriting(name.c_str());
					try {
						const Handle<GameMap>& map = GetWorld()->GetMap();
						if (!map)
							SPRaise("No map loaded");
						map->Save(stream.get());
					} catch (...) {
						throw;
					}
				}

				std::string msg = _Tr("Client", "Map saved: {0}", name);
				ShowAlert(msg, AlertType::Notice);
				SPLog("Map saved: %s", name.c_str());
			} catch (const Exception& ex) {
				std::string msg = _Tr("Client", "Saving map failed: ");
				msg += ex.GetShortMessage();
				ShowAlert(msg, AlertType::Error);
				SPLog("Saving map failed: %s", ex.what());
			} catch (const std::exception& ex) {
				std::string msg = _Tr("Client", "Saving map failed: ");
				msg += ex.what();
				ShowAlert(msg, AlertType::Error);
				SPLog("Saving map failed: %s", ex.what());
			}
		}

		std::string Client::MapShotPath() {
			char buf[32];
			const int maxShotIndex = 10000;
			for (int i = 0; i < maxShotIndex; i++) {
				snprintf(buf, sizeof(buf), "Mapshots/shot%04d.vxl", nextMapShotIndex);
				if (FileManager::FileExists(buf)) {
					nextMapShotIndex++;
					if (nextMapShotIndex >= maxShotIndex)
						nextMapShotIndex = 0;
					continue;
				}

				return buf;
			}

			SPRaise("No free file name");
		}

#pragma mark - Chat Messages

		void Client::PlayerSentChatMessage(Player& p, bool global, const std::string& msg) {
			std::string msgType = global
				? _Tr("Client", "Global") : _Tr("Client", "Team");
			std::string playerNameStr = p.GetName();
			std::string teamNameStr = p.IsSpectator()
				? _Tr("Client", "Spectator") : p.GetTeamName();
			NetLog("[%s] %s (%s): %s",
				msgType.c_str(), playerNameStr.c_str(),
				teamNameStr.c_str(), msg.c_str());

			std::string state = "";
			if (!p.IsAlive()) {
				state = _Tr("Client", "(DEAD)");
			} else if (p.IsSpectator()) {
				state = _Tr("Client", "(SPEC)");
			}

			std::string s;

			// add prefix
			if (global) {
				s += _Tr("Client", "[Global]");
				s += " ";
			}

			// add player name (team-colored)
			s += ChatWindow::TeamColorMessage(playerNameStr, p.GetTeamId());

			// add player state
			if (!state.empty()) {
				s += " ";
				s += ChatWindow::ColoredMessage(state, MsgColorGray);
			}

			// add teamamate coord
			if (!global && !p.IsSpectator() && p.IsAlive()) {
				std::string coord = mapView->ToGrid(p.GetPosition().GetXY());		
				s += " ";
				s += ChatWindow::ColoredMessage("(" + coord + ")", MsgColorGreen);
			}

			s += ": ";
			s += msg;
			scriptedUI->RecordChatLog(s, ConvertColorRGBA(p.GetColor()));

			// filters chat messages (but they can still be found in logs)
			if (cg_ignoreChatMessages && !p.IsLocalPlayer())
				return;

			chatWindow->AddMessage(s);

			if (!IsMuted()) {
				Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Feedback/Chat.opus");
				AudioParam params;
				params.volume = (float)cg_chatBeep;
				audioDevice->PlayLocal(c.GetPointerOrNull(), params);
			}
		}

#pragma mark - Teamplay

		void Client::TeamplayConfigured(uint8_t features, float northX, float northY) {
			SPADES_MARK_FUNCTION();

			teamplay->ApplyConfig(features, northX, northY);

			const Vector2& north = teamplay->GetNorth();
			NetLog("Teamplay config: features 0x%02x, north (%.3f, %.3f)",
				   (unsigned int)teamplay->GetFeatures(), north.x, north.y);
		}

		void Client::TeamplayPingReceived(int playerId, Vector3 position, float duration,
												  uint8_t surfaces, const IntVector3& color,
												  std::string reason) {
			SPADES_MARK_FUNCTION();

			// No feature bit gates this: a relayed ping is drawn on the surfaces the
			// packet names, and a server that wants one unseen does not send it.
			std::string who = (playerId == kServerPlayerId)
				? _Tr("Client", "The server")
				: world ? world->GetPlayerName(playerId) : std::string();

			NetLog("[Ping] %s @ (%.1f, %.1f, %.1f) for %.1fs: %s", who.c_str(),
				   position.x, position.y, position.z, duration, reason.c_str());

			// A client shows who pinged, and where the name goes is its own business: the
			// world marker normally carries it. A player's ping that never asked for the
			// world surface has no marker to carry a name, so the chat log names the
			// sender instead. A server ping (`255`) has no sender to show, so it stays on
			// exactly the surfaces its packet named.
			uint8_t placed = Teamplay::ResolveSurfaces(surfaces);
			if (duration != 0.0F && !(placed & Teamplay::SurfaceWorld) &&
				playerId != kServerPlayerId) {
				std::string line = who;
				if (!reason.empty())
					line += line.empty() ? reason : ": " + reason;
				if (!line.empty())
					chatWindow->AddMessage(line);
			}

			teamplay->SetPing(playerId, position, duration, surfaces, color, std::move(reason));

			// A ping is a callout: it has to register even when the player is looking
			// somewhere else, so it gets an audible cue as well as a marker. Taking one
			// away is not a callout and stays silent.
			if (duration != 0.0F && !IsMuted()) {
				Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Feedback/Beep1.opus");
				audioDevice->PlayLocal(c.GetPointerOrNull(), AudioParam());
			}
		}

		void Client::TeamplayMarkReceived(int playerId, float duration, uint8_t surfaces,
												  uint8_t flags, const IntVector3& color,
												  std::string reason) {
			SPADES_MARK_FUNCTION();

			NetLog("[ESP Mark] player %d, duration %.1f, surfaces 0x%02x, flags 0x%02x, "
				   "colour (%d, %d, %d): %s", playerId, duration, (unsigned int)surfaces,
				   (unsigned int)flags, color.x, color.y, color.z, reason.c_str());

			teamplay->SetMark(playerId, duration, surfaces, flags, color, std::move(reason));

			// DIAGNOSTIC v178cu: what the map holds once the packet is
			// in it. The flags the head pulse rides, said again from
			// the mark the map holds, that the log tells the two apart.
			if (flags & Teamplay::MarkFlagPulseHead) {
				auto mark = teamplay->GetMark(playerId);
				if (mark)
					NetLog("[Mark held] id %d pulseHead %d", playerId,
					       mark->pulseHead ? 1 : 0);
			}
		}

		void Client::TeamplayPlayerSpawned(int playerId) {
			teamplay->PlayerSpawned(playerId);
		}

#pragma mark - Damage Markers

		void Client::DamageMarkerReceived(int playerId, int amount) {
			SPADES_MARK_FUNCTION();

			if (!cg_damageIndicators || amount == 0 || !world)
				return;
			if (playerId < 0 || playerId >= static_cast<int>(world->GetNumPlayerSlots()))
				return;

			// Damage the local player dealt to itself has no one to float over: the
			// number would sit inside the camera.
			auto victim = world->GetPlayer(static_cast<unsigned int>(playerId));
			if (!victim || victim->IsLocalPlayer())
				return;

			// The server sends one packet per hit, so the pellets of a shotgun blast
			// arrive as a burst. Every packet received during a frame is handled before
			// `time` advances, so hits on the same player within one frame add up to one
			// number, as the client's own prediction does for a single shot (see
			// `BulletHitPlayer`). A time window instead would also fold together
			// consecutive shots of an automatic weapon.
			for (auto it = damageIndicators.rbegin(); it != damageIndicators.rend(); ++it) {
				DamageIndicator& indicator = *it;
				if (indicator.playerId != playerId || indicator.lastHitTime != time)
					continue;
				if ((indicator.damage < 0) != (amount < 0))
					continue; // damage and heals are never folded into one number

				indicator.Accumulate(amount, time);
				return;
			}

			damageIndicators.push_back(
			  DamageIndicator::Make(playerId, amount, victim->GetEye(), time, true));
		}

		bool Client::ResolveCrosshairWorldPos(Vector3& out) {
			SPADES_MARK_FUNCTION();

			if (!world)
				return false;

			auto maybePlayer = world->GetLocalPlayer();
			if (!maybePlayer)
				return false;

			Player& p = maybePlayer.value();
			if (p.IsSpectator() || !p.IsAlive())
				return false;

			World::WeaponRayCastResult res =
			  world->WeaponRayCast(p.GetEye(), p.GetFront(), p.GetId());
			if (!res.hit || res.startSolid)
				return false;

			out = res.hitPos;
			return true;
		}

		void Client::SendTeamplayPingAtCrosshair() {
			SPADES_MARK_FUNCTION();

			// The extension gates pinging on the server's policy, and a server that
			// never negotiated the extension leaves every bit clear. Say so instead of
			// swallowing the key, so the binding never looks broken.
			if (!teamplay->CanSendPing()) {
				ShowAlert(_Tr("Client", "This server does not allow team pings."),
						  AlertType::Notice);
				return;
			}

			// A dead player does not ping: waiting to respawn is not a vantage point,
			// and a corpse pointing at things the living cannot see is a way of
			// spectating the enemy. Resolving finds nothing for a dead player.
			Vector3 pos;
			if (!ResolveCrosshairWorldPos(pos))
				return;

			// The reason is deliberately left empty — a neutral "look here" marker.
			// Deriving it from what the crosshair is on would turn the ping key into a
			// confirmation that an enemy is under the crosshair with line of sight. The
			// pie menu is where a player says what they mean, deliberately. No
			// client-side rate limit: throttling is the server's job.
			activeNet->SendTeamplayPing(pos, std::string());
		}

		void Client::ServerSentMessage(bool system, const std::string& prefixed) {
			// The prefix only says where the message is shown; it is never part of
			// the words, in the log or in the chat window.
			const std::string prefix = prefixed.substr(0, 3);
			const bool big = prefix == CHATPREFIX_BIG;
			stmp::optional<AlertType> alert;
			if (prefix == CHATPREFIX_NOTICE)
				alert = AlertType::Notice;
			else if (prefix == CHATPREFIX_WARNING)
				alert = AlertType::Warning;
			else if (prefix == CHATPREFIX_ERROR)
				alert = AlertType::Error;
			const std::string msg = big || alert ? prefixed.substr(3) : prefixed;

			NetLog("%s", msg.c_str());
			scriptedUI->RecordChatLog(msg);

			if (cg_serverAlert) {
				if (big) {
					centerMessageView->AddMessage(msg);
					return;
				} else if (alert) {
					ShowAlert(msg, *alert);
					return;
				}
			}

			// With alerts off, a typed line (Message Types) is still a server line:
			// shown without the prefix that marks its type, not with "%% " on it.
			if (!cg_serverAlert) {
				for (const char* prefix : {CHATPREFIX_BIG, CHATPREFIX_NOTICE, CHATPREFIX_WARNING,
				                           CHATPREFIX_ERROR}) {
					if (msg.compare(0, 3, prefix) == 0) {
						chatWindow->AddMessage(
						  ChatWindow::ColoredMessage(msg.substr(3), MsgColorSysInfo));
						return;
					}
				}
			}

			// Display system messages in yellow
			if (system) {
				chatWindow->AddMessage(ChatWindow::ColoredMessage(msg, MsgColorSysInfo));
				return;
			}

			// Display private messages in green
			if (msg.substr(0, 8) == "PM from ") {
				if (cg_ignorePrivateMessages)
					return;

				// play chat sound
				if (!IsMuted()) {
					Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Feedback/Chat.opus");
					AudioParam params;
					params.volume = (float)cg_chatBeep;
					audioDevice->PlayLocal(c.GetPointerOrNull(), params);
				}

				std::string s = _Tr("Client", "[PM] ");
				s += ChatWindow::ColoredMessage(msg.substr(8), MsgColorGreen);
				chatWindow->AddMessage(s);
				return;
			}

			chatWindow->AddMessage(msg);
		}

#pragma mark - Follow / Spectate

		void Client::FollowNextPlayer(bool reverse) {
			stmp::optional<Player&> maybePlayer = world->GetLocalPlayer();

			// In demo mode, there's no local player - we're always spectating
			bool localPlayerIsSpectating = true;
			bool skipDeadPlayers = false;
			int localPlayerId = -1;

			if (maybePlayer) {
				Player& localPlayer = maybePlayer.value();
				bool localPlayerIsSpectador = localPlayer.IsSpectator();
				localPlayerIsSpectating = localPlayerIsSpectador || staffSpectating;
				skipDeadPlayers = !localPlayerIsSpectador && cg_skipDeadPlayersWhenDead;
				localPlayerId = localPlayer.GetId();
			}

			int nextId = FollowsNonLocalPlayer(GetCameraMode())
				? followedPlayerId : localPlayerId;

			auto slots = world->GetNumPlayerSlots();

			// Ensure nextId is valid
			if (nextId < 0 || nextId >= static_cast<int>(slots))
				nextId = 0;

			int startId = nextId;
			do {
				reverse ? --nextId : ++nextId;

				if (nextId >= static_cast<int>(slots))
					nextId = 0;
				if (nextId < 0)
					nextId = static_cast<int>(slots - 1);

				stmp::optional<Player&> p = world->GetPlayer(nextId);
				if (!p || p->IsSpectator())
					continue; // Do not follow a non-existent player or spectator
				if (!localPlayerIsSpectating && maybePlayer && !p->IsTeammate(maybePlayer.value()))
					continue; // Skip enemies unless the local player is a spectator
				if (skipDeadPlayers && !p->IsAlive())
					continue; // Skip dead players if the local player is not a spectator

				// Do not follow a player with an invalid state
				if (p->GetFront().GetSquaredLength() < 0.01F)
					continue;

				break;
			} while (nextId != startId);

			followedPlayerId = nextId;
			followCameraState.enabled = IsDemoMode() || staffSpectating || (followedPlayerId != localPlayerId);
		}

		// The dress a gun wears: the best upgrade owned for its class.
		// A class's dresses are tiers of one ladder - 1, 2, 3 - and the
		// class wears the highest tier its owner has bought, at once if
		// the swing can show it, on the respawn a class change takes
		// otherwise. No card owned, or a world the store never stood
		// in, wears the stock weapon.
		std::string Client::WeaponDressFor(int gun) const {
			if (gun < 0 || gun > 4)
				return "";
			const StoreState& st = GetStoreState();
			if (!st.received)
				return "";
			int best = 0;
			const char* dress = nullptr;
			for (std::size_t i = 0;
			     i < training::store::kItemCount; ++i) {
				const auto& it = training::store::kItems[i];
				if (it.effect != training::store::kEffectWeaponSkin ||
				    it.dress == nullptr ||
				    static_cast<int>(it.arg) != gun)
					continue;
				if (it.tier <= best ||
				    st.level_of(static_cast<int>(i)) < 1)
					continue;
				best = it.tier;
				dress = it.dress;
			}
			return dress != nullptr ? std::string(dress) : std::string();
		}

		// The tier of the dress a gun wears: the best owned rung of
		// its class's ladder, zero when the stock weapon shows. The
		// charm rides on it - one charm a rung.
		int Client::WeaponDressTierFor(int gun) const {
			if (gun < 0 || gun > 4)
				return 0;
			const StoreState& st = GetStoreState();
			if (!st.received)
				return 0;
			int best = 0;
			for (std::size_t i = 0;
			     i < training::store::kItemCount; ++i) {
				const auto& it = training::store::kItems[i];
				if (it.effect != training::store::kEffectWeaponSkin ||
				    it.dress == nullptr ||
				    static_cast<int>(it.arg) != gun)
					continue;
				if (it.tier <= best ||
				    st.level_of(static_cast<int>(i)) < 1)
					continue;
				best = it.tier;
			}
			return best;
		}

		// The rung a gun FIGHTS at: the dress tier is the word, but the
		// ladder's floor is one - the first rung is the class's own
		// starting shape, worn free - and only a world the store stood
		// in has a ladder at all. Zero is the stock gun.
		int Client::WeaponGameTierFor(int gun) const {
			if (gun < 0 || gun > 3)
				return 0;
			if (!GetStoreState().received)
				return 0;
			const int dress = WeaponDressTierFor(gun);
			return dress < 1 ? 1 : dress;
		}

		// The local player's gun in hand and spade, dressed in the rungs
		// the store's word says: the stats, the reach and the kick they
		// fight with, read from the tiers table the server pays its
		// damage out of too. The gun's tier rides the weapon object,
		// which a respawn makes anew; the spade's scales ride the player.
		// A world the store stood in is the Tower Defense range, where
		// nothing runs out: the gun's reserve never falls and no block
		// is spent on a placement, so both are read as standing full.
		void Client::ApplyWeaponTiers() {
			if (!world)
				return;
			stmp::optional<Player&> p = world->GetLocalPlayer();
			if (!p)
				return;
			const bool td = GetStoreState().received;
			const int gun = static_cast<int>(p->GetWeaponType());
			if (gun >= 0 && gun <= 2) {
				p->GetWeapon().SetTier(WeaponGameTierFor(gun));
				p->GetWeapon().SetUnlimited(td);
			}
			if (td)
				p->RefillBlocks();
			const training::tiers::SpadeSpec& sp =
				training::tiers::kSpade[WeaponGameTierFor(3)];
			p->SetSpadeScales(sp.range, sp.chip);
			// The RPG dress on the grenade tool turns the tool's press
			// and release into a rocket's launch and its flight's aim:
			// the player owns a word for it whenever the dress is worn.
			p->SetRocketLauncher(WeaponDressTierFor(4) >= 1);
			// The war hands its grenades out by the wave, so the count on
			// the wire is the pouch's own truth, not anything the range
			// restocked. Only a refill rides back - a throw is never
			// unspent, and the tool keeps the count it paid out itself
			// until the server says the pouch is fuller.
			if (td && GetStoreState().grenades > p->GetNumGrenades())
				p->SetNumGrenades(GetStoreState().grenades);
		}

		// A file a dressed gun loads: the dress's own when its pak ships
		// one, the stock path when it does not, the same word the skin
		// scripts read.
		std::string Client::WeaponDressPath(int gun, const char* stock) const {
			const std::string dress = WeaponDressFor(gun);
			if (!dress.empty()) {
				const std::string dressed = dress + stock;
				if (PakFileExists(dressed))
					return dressed;
			}
			return stock;
		}
	} // namespace client
} // namespace spades