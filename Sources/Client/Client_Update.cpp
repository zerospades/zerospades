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

#include <cmath>

#include "Client.h"
#include "RocketEntity.h"

#include <Core/ConcurrentDispatch.h>
#include <Core/FileManager.h>
#include <Core/Settings.h>
#include <Core/Strings.h>

#include "IAudioChunk.h"
#include "IAudioDevice.h"

#include "BloodMarks.h"
#include "CenterMessageView.h"
#include "ChatWindow.h"
#include "ClientPlayer.h"
#include "ClientUI.h"
#include "Corpse.h"
#include "FallingBlock.h"
#include "BodyBurstEntity.h"
#include "GunProp.h"
#include "HeadBurstEntity.h"
#include "HurtRingView.h"
#include "ILocalEntity.h"
#include "MapView.h"
#include "PieMenuView.h"
#include "Teamplay.h"
#include "Tracer.h"

#include "GameMap.h"
#include "Grenade.h"
#include "Weapon.h"
#include "World.h"

#include "NetClient.h"
#include <Gui/TrainingHost.h>

SPADES_SETTING(cg_bodyBurstGore);
SPADES_SETTING(cg_headshotGore);
SPADES_SETTING(cg_spitDebug);

DEFINE_SPADES_SETTING(cg_ragdoll, "1");
SPADES_SETTING(cg_blood);
DEFINE_SPADES_SETTING(cg_ejectBrass, "1");
DEFINE_SPADES_SETTING(cg_ejectBrassLifetime, "1");
DEFINE_SPADES_SETTING(cg_throwWeapon, "1");
DEFINE_SPADES_SETTING(cg_throwWeaponLifetime, "1");
DEFINE_SPADES_SETTING(cg_hitFeedbackSoundGain, "0.2");
DEFINE_SPADES_SETTING(cg_headshotFeedbackSoundGain, "0.2");
DEFINE_SPADES_SETTING(cg_deathSoundGain, "0.2");
DEFINE_SPADES_SETTING(cg_respawnSoundGain, "1");
DEFINE_SPADES_SETTING(cg_killSounds, "0");
DEFINE_SPADES_SETTING(cg_killSoundsPitch, "1");
DEFINE_SPADES_SETTING(cg_killSoundsGain, "0.2");
// A short sound on every kill of yours (in a headset a buzz in the gun hand too).
DEFINE_SPADES_SETTING(cg_killConfirmSound, "1");
DEFINE_SPADES_SETTING(cg_tracers, "1");
DEFINE_SPADES_SETTING(cg_hitLog, "0");
DEFINE_SPADES_SETTING(cg_killfeedIcons, "1");
DEFINE_SPADES_SETTING(cg_killfeedStreaks, "1");
DEFINE_SPADES_SETTING(cg_killfeedDistance, "1");
DEFINE_SPADES_SETTING(cg_classicSprinting, "0");
DEFINE_SPADES_SETTING(cg_autoUnscope, "0");
DEFINE_SPADES_SETTING(cg_spectatorNoclip, "0");

SPADES_SETTING(cg_centerMessage);
SPADES_SETTING(cg_holdAimDownSight);
SPADES_SETTING(cg_damageIndicators);
// For tests: the trigger held down (a profile of sustained fire, core_profile)
DEFINE_SPADES_SETTING(cg_debugHoldFire, "0");
SPADES_SETTING(cg_corpseDisableGravity);

SPADES_SETTING(cg_killfeedFadeTime);

namespace spades {
	namespace client {

		void Client::SpatterBlood(const Vector3& pos, const Vector3& vel) {
			// thin public wrapper for HeadBurstEntity: bloodMarks is private
			if (bloodMarks)
				bloodMarks->Spatter(pos, vel, false);
		}

#pragma mark - World States

		float Client::GetSprintState() {
			stmp::optional<ClientPlayer&> p = GetLocalClientPlayer();
			if (!p)
				return 0.0F;
			return p->GetSprintState();
		}

		float Client::GetAimDownState() {
			stmp::optional<ClientPlayer&> p = GetLocalClientPlayer();
			if (!p)
				return 0.0F;
			return p->GetAimDownState();
		}

		bool Client::CanLocalPlayerUseTool() {
			if (!world)
				return false;
			stmp::optional<Player&> p = world->GetLocalPlayer();
			if (!p || !p->IsAlive())
				return false;

			stmp::optional<ClientPlayer&> clientPlayer = GetLocalClientPlayer();

			// Player is unable to use a tool while/soon after sprinting
			if (clientPlayer->GetSprintState() > 0 || p->GetInput().sprint)
				return false;

			// Player is unable to use a tool while switching to another tool
			if (clientPlayer->IsChangingTool())
				return false;

			return true;
		}

		bool Client::CanLocalPlayerUseWeapon() {
			if (!CanLocalPlayerUseTool())
				return false;

			// Player is unable to use weapon while reloading (except shotgun)
			Weapon& weapon = world->GetLocalPlayer()->GetWeapon();
			if (weapon.IsAwaitingReloadCompletion() && !weapon.IsReloadSlow())
				return false;

			// Player runs out of ammo
			if (weapon.GetAmmo() == 0)
				return false;

			return true;
		}

		bool Client::CanLocalPlayerReloadWeapon() {
			Weapon& weapon = world->GetLocalPlayer()->GetWeapon();

			// Playing reload animation or reloading on the server
			if (weapon.IsAwaitingReloadCompletion())
				return false;

			if (weapon.IsClipFull())
				return false; // clip already full
			if (weapon.GetStock() == 0)
				return false; // no stock ammo
			if (weapon.IsShooting() && weapon.GetAmmo() > 0)
				return false; // can't reload while firing

			// Player is unable to reload while switching to another tool
			if (GetLocalClientPlayer()->IsChangingTool())
				return false;

			return true;
		}

		stmp::optional<ClientPlayer&> Client::GetLocalClientPlayer() {
			if (!world || !world->GetLocalPlayerIndex())
				return {};

			return clientPlayers.at(static_cast<std::size_t>(*world->GetLocalPlayerIndex()));
		}

#pragma mark - World Actions

		void Client::SetBlockColor(IntVector3 color) {
			if (!world)
				return;
			stmp::optional<Player&> p = world->GetLocalPlayer();
			if (!p)
				return;
			p->SetHeldBlockColor(color);
			activeNet->SendHeldBlockColor();
		}

		/** Captures the color of the block player is looking at. */
		void Client::CaptureColor() {
			Player& p = world->GetLocalPlayer().value();

			World::WeaponRayCastResult res;
			res = world->WeaponRayCast(p.GetToolOrigin(), p.GetToolDirection(), p.GetId());

			IntVector3 col;
			if (res.hit) {
				if (res.playerId) {
					Player& player = world->GetPlayer(res.playerId.value()).value();
					col = player.IsToolBlock() ? player.GetBlockColor() : player.GetColor();
				} else {
					col = IntVectorFromColor(
					  map->GetColorWrapped(res.blockPos.x, res.blockPos.y, res.blockPos.z));
				}
			} else if (IsVRActive()) {
				// In a headset, X at the sky did this by accident, and the fog's
				// grey looked like the colour resetting itself (a tester's report).
				return;
			} else {
				col = world->GetFogColor();
			}

			p.SetHeldBlockColor(col);
			activeNet->SendHeldBlockColor();
		}

		void Client::SetSelectedTool(Player::ToolType type, bool quiet) {
			if (type == world->GetLocalPlayer()->GetTool())
				return;
			lastTool = world->GetLocalPlayer()->GetTool();
			hasLastTool = true;
			aimingDownSight = false;
			hotBarIconState = 1.0F;
			world->GetLocalPlayer()->SetTool(type);

			if (!quiet) {
				Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Weapons/SwitchLocal.opus");
				audioDevice->PlayLocal(c.GetPointerOrNull(), MakeVector3(0.4F, -0.3F, 0.5F), AudioParam());
			}
		}

#pragma mark - World Update

		void Client::UpdateWorld(float dt, float gameplayDt) {
			SPADES_MARK_FUNCTION();

			// Mods changed the skin scripts: build the players' skins again.
			for (std::size_t i = 0; i < clientPlayers.size(); i++) {
				if (clientPlayers[i] && !clientPlayers[i]->HasCurrentSkins())
					PlayerObjectSet(static_cast<int>(i));
			}
			EnsureClientPlayers();

			stmp::optional<Player&> maybePlayer = world->GetLocalPlayer();

			bool isDemoMode = IsDemoMode();
			bool isDemoPaused = isDemoMode && demoNet->IsPaused();

			if (maybePlayer) {
				Player& player = maybePlayer.value();

				bool localPlayerIsAlive = player.IsAlive();
				bool localPlayerIsSpectator = player.IsSpectator() || staffSpectating;

				// disable input when UI is open
				if (NeedsAbsoluteMouseCoordinate()) {
					weapInput = WeaponInput();

					if (!AcceptsTextInput()) {
						// don't reset player input when chat box is open
						// this way player movement isn't interrupted
						// https://github.com/yvt/openspades/issues/215
						// TODO: make this configurable
						playerInput = PlayerInput();
						largeMapView->SetZoom(false);
						scoreboardVisible = false;
					}

					// reset all "delayed actions"
					reloadKeyPressed = false;
					debugHitTestZoom = false;
					spectatorZoom = false;
					teamOverlayHeld = false;
				}

				if (localPlayerIsSpectator) {
					UpdateLocalSpectator(dt);
				} else if (localPlayerIsAlive) {
					UpdateLocalPlayer(dt);
				} else { // update dead
					int count = (int)roundf(player.GetTimeToRespawn());
					if (count != lastRespawnCount) {
						if (count > 0 && count <= 3) {
							Handle<IAudioChunk> c = (count == 1)
								? audioDevice->RegisterSound("Sounds/Feedback/Beep1.opus")
								: audioDevice->RegisterSound("Sounds/Feedback/Beep2.opus");
							AudioParam param;
							param.volume = cg_respawnSoundGain;
							audioDevice->PlayLocal(c.GetPointerOrNull(), param);
						}
						lastRespawnCount = count;
					}
				}

				// handle health updates
				int health = player.GetHealth(); // current health
				if (health != lastHealth) {
					if (health < lastHealth) { // ouch!
						static constexpr std::array<const char*, 4> snds = {
						  "Sounds/Weapons/Impacts/FleshLocal1.opus",
						  "Sounds/Weapons/Impacts/FleshLocal2.opus",
						  "Sounds/Weapons/Impacts/FleshLocal3.opus",
						  "Sounds/Weapons/Impacts/FleshLocal4.opus"
						};
						Handle<IAudioChunk> c = audioDevice->RegisterSound(SampleRandomElement(snds));
						audioDevice->PlayLocal(c.GetPointerOrNull(), AudioParam());

						float hpper = health / 100.0F;
						int cnt = 18 - (int)(hpper * 8.0F);
						hurtSprites.resize(std::max(cnt, 6));
						for (size_t i = 0; i < hurtSprites.size(); i++) {
							HurtSprite& spr = hurtSprites[i];
							spr.angle = SampleRandomFloat() * kTwoPi;
							spr.scale = 0.2F + SampleRandomFloat() * SampleRandomFloat() * 0.7F;
							spr.horzShift = SampleRandomFloat();
							spr.strength = 0.3F + SampleRandomFloat() * 0.7F;
							if (hpper > 0.5F)
								spr.strength *= 1.5F - hpper;
						}

						if (lastHealth > 0)
							lastHurtTime = time;
						lastHealTime = -100.0F;
						damageTaken = lastHealth - health;
					} else {
						lastHurtTime = -100.0F;
						if (lastHealth > 0)
							lastHealTime = time;
						damageTaken = 0;
					}

					lastHealth = health;
				}

				// handle score updates
				int score = player.GetScore();
				if (score != lastScore)
					lastScore = score;
			} else if (isDemoMode) {
				// In demo mode with no local player, still update spectator camera
				UpdateLocalSpectator(dt);
			}

			// Check if demo is paused - freeze game objects but allow camera movement
			if (!isDemoPaused) {
#if 0
				// dynamic time step
				// physics diverges from server
				world->Advance(dt);
#else
				// accurately resembles server's physics
				// but not smooth
				if (gameplayDt > 0.0F)
					worldSubFrame += gameplayDt;

				// physics runs at exactly ~60fps to stay in step with the server
				float frameStep = 1.0F / 60.0F;
				while (worldSubFrame >= frameStep) {
					world->Advance(frameStep);
					worldSubFrame -= frameStep;
				}

				// orientation smoothing is presentation only and settles at a rate
				// independent of the call rate, so one call per frame is enough
				world->UpdatePlayersSmooth(gameplayDt);
#endif
				// update player view (doesn't affect physics/game logics)
				for (const auto& clientPlayer : clientPlayers) {
					if (clientPlayer)
						clientPlayer->Update(gameplayDt);
				}

				// corpse never accesses audio nor renderer, so
				// we can do it in the separate thread
				class CorpseUpdateDispatch : public ConcurrentDispatch {
					Client& client;
					float dt;

				public:
					CorpseUpdateDispatch(Client& c, float dt) : client{c}, dt{dt} {}
					void Run() override {
						for (const auto& c : client.corpses) {
							for (int i = 0; i < 4; i++)
								c->Update(dt / 4.0F);
						}
					}
				};

				// run corpse update concurrently while the main thread processes other entities
				CorpseUpdateDispatch corpseDispatch{*this, gameplayDt};
				corpseDispatch.Start();

				// local entities should be done in the client thread
				{
					decltype(localEntities)::iterator it;
					std::vector<decltype(it)> its;
					for (it = localEntities.begin(); it != localEntities.end(); it++) {
						if (!(*it)->Update(gameplayDt))
							its.push_back(it);
					}
					for (const auto& it : its)
						localEntities.erase(it);
				}

				// update blood marks
				bloodMarks->Update(gameplayDt);

				// wait for corpse update to finish
				corpseDispatch.Join();

				// update grenade tracers
				const auto& grenades = world->GetAllGrenades();
				for (auto it = grenadeTracers.begin(); it != grenadeTracers.end();) {
					if (it->second.fadeTime >= 0) {
						it->second.fadeTime -= dt;
						it = (it->second.fadeTime <= 0) ? grenadeTracers.erase(it) : std::next(it);
						continue;
					}
					bool found = false;
					for (const auto& nade : grenades) {
						if (nade.get() == it->first) {
							found = true;
							break;
						}
					}
					if (!found)
						it->second.fadeTime = it->second.fadeDuration;
					++it;
				}
				for (const auto& nade : grenades) {
					auto& trace = grenadeTracers[nade.get()];
					if (trace.positions.empty()) {
						auto ownerPlayer = world->GetPlayer(nade->GetOwnerId());
						if (ownerPlayer)
							trace.color = ConvertColorRGB(ownerPlayer->GetColor());
					}
					trace.positions.push_back(nade->GetPosition());
				}

				// spawn snow particles when christmas season is active
				if (isChristmasOn)
					EmitSnowflakes(lastSceneDef.viewOrigin);
			}

			if (grenadeVibration > 0.0F) {
				grenadeVibration -= dt;
				if (grenadeVibration < 0.0F)
					grenadeVibration = 0.0F;
			}

			if (grenadeVibrationSlow > 0.0F) {
				grenadeVibrationSlow -= dt;
				if (grenadeVibrationSlow < 0.0F)
					grenadeVibrationSlow = 0.0F;
			}

			if (hotBarIconState > 0.0F) {
				hotBarIconState -= dt * 10.0F;
				if (hotBarIconState < 0.0F)
					hotBarIconState = 0.0F;
			}

			if (hitFeedbackIconState > 0.0F) {
				hitFeedbackIconState -= dt * 4.0F;
				if (hitFeedbackIconState < 0.0F)
					hitFeedbackIconState = 0.0F;
			}

			// Ping and mark lifetimes are counted by the client: a finite Duration needs
			// no removal packet from the server, so they are expired here.
			teamplay->Update(dt);

			{
				// Ease the team overlay so releasing the key does not snap it away.
				constexpr float kTeamOverlayFadeRate = 14.0F;
				float target = teamOverlayHeld ? 1.0F : 0.0F;
				teamOverlayAlpha += (target - teamOverlayAlpha) *
									std::min(1.0F, dt * kTeamOverlayFadeRate);
				if (teamOverlayAlpha < 0.001F)
					teamOverlayAlpha = 0.0F;
				if (teamOverlayAlpha > 0.999F)
					teamOverlayAlpha = 1.0F;
			}

			if (debugHitTestZoom) {
				debugHitTestZoomState += dt * 5.0F;
				if (debugHitTestZoomState > 1.0F)
					debugHitTestZoomState = 1.0F;
			} else {
				debugHitTestZoomState -= dt * 5.0F;
				if (debugHitTestZoomState < 0.0F)
					debugHitTestZoomState = 0.0F;
			}

			if (spectatorZoom) {
				spectatorZoomState += dt * 3.0F;
				if (spectatorZoomState > 1.0F)
					spectatorZoomState = 1.0F;
			} else {
				spectatorZoomState -= dt * 5.0F;
				if (spectatorZoomState < 0.0F)
					spectatorZoomState = 0.0F;
			}

			// update minimap sound indicators
			for (auto it = soundFeedbackIndicators.begin(); it != soundFeedbackIndicators.end();) {
				it->fade -= dt * 4.0F;
				if (it->fade <= 0.0F) {
					it = soundFeedbackIndicators.erase(it);
					continue;
				}
				++it;
			}
		}

		/** Handles movement of spectating local player. */
		void Client::UpdateLocalSpectator(float dt) {
			SPADES_MARK_FUNCTION();

			if (GetCameraMode() != ClientCameraMode::Free)
				return;

			auto& freeState = freeCameraState;

			Vector3 lastPos = freeState.position;
			freeState.velocity *= powf(0.3F, dt);
			freeState.position += freeState.velocity * dt;

			if (freeState.position.x < 0.0F)
				freeState.velocity.x = fabsf(freeState.velocity.x) * 0.2F;
			if (freeState.position.y < 0.0F)
				freeState.velocity.y = fabsf(freeState.velocity.y) * 0.2F;
			if (freeState.position.x > static_cast<float>(map->Width()))
				freeState.velocity.x = fabsf(freeState.velocity.x) * -0.2F;
			if (freeState.position.y > static_cast<float>(map->Height()))
				freeState.velocity.y = fabsf(freeState.velocity.y) * -0.2F;
			if (freeState.position.z > static_cast<float>(map->Depth()))
				freeState.velocity.z = fabsf(freeState.velocity.z) * -0.2F;

			freeState.position = lastPos + freeState.velocity * dt;

			// check collision
			if (!cg_spectatorNoclip) {
				GameMap::RayCastResult minResult{};
				float minDist = 1.0E+10F;
				Vector3 minShift = MakeVector3(0.0F, 0.0F, 0.0F);

				const Vector3 dir = freeState.position - lastPos;
				const Vector3 normDir = dir.Normalize();

				if (freeState.velocity.GetSquaredLength() < 0.01F) {
					freeState.position = lastPos;
					freeState.velocity *= 0.0F;
				} else {
					for (int sx = -1; sx <= 1; sx++)
					for (int sy = -1; sy <= 1; sy++)
					for (int sz = -1; sz <= 1; sz++) {
						Vector3 shift = {sx * 0.1F, sy * 0.1F, sz * 0.1F};

						GameMap::RayCastResult res = map->CastRay2(lastPos + shift, normDir, 16);
						if (res.hit == false || res.startSolid)
							continue;

						Vector3 hitPos = res.hitPos - freeState.position - shift;
						if (Vector3::Dot(hitPos, dir) >= 0.0F)
							continue;

						float dist = Vector3::Dot(hitPos, normDir);
						if (dist < minDist) {
							minResult = res;
							minDist = dist;
							minShift = shift;
						}
					}
				}

				if (minDist < 1.0E+9F) {
					Vector3 hitPos = minResult.hitPos - minShift;
					Vector3 normal = MakeVector3(minResult.normal);
					freeState.position = hitPos + (normal * 0.02F);

					// bounce
					float dot = Vector3::Dot(freeState.velocity, normal);
					freeState.velocity -= normal * (dot * 1.2F);
				}
			}

			// acceleration
			Vector3 front;
			Vector3 up = {0, 0, -1};

			auto& sharedState = followAndFreeCameraState;
			front.x = cosf(sharedState.pitch) * -cosf(sharedState.yaw);
			front.y = cosf(sharedState.pitch) * -sinf(sharedState.yaw);
			front.z = sinf(sharedState.pitch);

			Vector3 right = -Vector3::Cross(up, front).Normalize();
			up = Vector3::Cross(right, front).Normalize();

			float f = dt * 32.0F;
			if (playerInput.sprint)
				f *= 3.0F;
			else if (playerInput.sneak)
				f *= 0.5F;

			front *= f;
			right *= f;
			up *= f;

			if (playerInput.moveForward)
				freeState.velocity += front;
			else if (playerInput.moveBackward)
				freeState.velocity -= front;

			if (playerInput.moveLeft)
				freeState.velocity -= right;
			else if (playerInput.moveRight)
				freeState.velocity += right;

			if (playerInput.jump)
				freeState.velocity += up;
			else if (playerInput.crouch)
				freeState.velocity -= up;

			// The drag bounds the speed, but not below 100: sprinting along a diagonal
			// settles at about 140. Only a speed that is no longer a number is wrong.
			SPAssert(std::isfinite(freeState.velocity.GetLength()));
		}

		/** Handles movement of joined local player. */
		void Client::UpdateLocalPlayer(float dt) {
			SPADES_MARK_FUNCTION();

			Player& player = world->GetLocalPlayer().value();
			Weapon& weapon = player.GetWeapon();

			// raw client input; restrictions are applied before
			// sending to the server and passing to the player object.
			PlayerInput inp = playerInput;
			WeaponInput winp = weapInput;
			if ((int)cg_debugHoldFire)
				winp.primary = true;

			bool isToolWeapon = player.IsToolWeapon();
			bool isWeaponShotgun = weapon.IsReloadSlow();
			bool isToggleADSMode = isToolWeapon && !cg_holdAimDownSight;

			// Nothing acts while the pie menu is held. Aiming down sights is the one
			// exception: it is a stance a weapon holds rather than an action, so a
			// scoped player stays scoped through the menu. Every other tool's
			// secondary digs, builds or cooks a grenade, and must stop.
			if (pieMenuView && pieMenuView->IsOpen()) {
				winp.primary = false;
				if (!isToolWeapon)
					winp.secondary = false;
			}

			// stop sprinting if player is moving too slow
			float vel2D = player.GetVelocity().GetSquaredLength2D();
			if (vel2D < 0.01F && !cg_classicSprinting)
				inp.sprint = false;

			// stop sprinting when crouching or sneaking
			if (inp.crouch || inp.sneak)
				inp.sprint = false;

			// don't allow jumping in the air
			if (inp.jump && !player.IsOnGroundOrWade())
				inp.jump = false;

			// can't use a tool while sprinting or switching to another tool, etc.
			if (!CanLocalPlayerUseTool()) {
				winp.primary = false;
				winp.secondary = false;
				aimingDownSight = false;
				player.SetBlockCursorDragging(false);
			}

			if (isToolWeapon) {
				// disable firing if the player is out of ammo
				if (weapon.GetAmmo() == 0)
					winp.primary = false;

				// disable weapon while reloading (except for shotgun)
				if (weapon.IsAwaitingReloadCompletion() && !isWeaponShotgun) {
					winp.primary = false;
					winp.secondary = false;
					aimingDownSight = false;
				}

				// sync secondary input from the ADS toggle state
				if (isToggleADSMode)
					winp.secondary = aimingDownSight;
			}

			// Aim training is shot from where you stand, as a range is: turning,
			// aiming, crouching and jumping, but no walking up to the targets.
			if (gui::TrainingHost::Get().IsAim()) {
				inp.moveForward = inp.moveBackward = false;
				inp.moveLeft = inp.moveRight = false;
				inp.sprint = false;
			}

			// set player input
			player.SetInput(inp);
			player.SetWeaponInput(winp);

			// read back what the player actually accepted
			PlayerInput actualInput = player.GetInput();
			//WeaponInput actualWeapInput = player.GetWeaponInput();

			// sync crouch input in case uncrouching was blocked by an obstacle
			inp.crouch = actualInput.crouch;

			// send player input
			{
				PlayerInput sentInput = inp;
				WeaponInput sentWeaponInput = winp;

				activeNet->SendPlayerInput(sentInput);
				activeNet->SendWeaponInput(sentWeaponInput);
			}

			// send weapon reload
			if (isToolWeapon && CanLocalPlayerReloadWeapon() && reloadKeyPressed) {
				// disable zoom while reloading (except for shotgun)
				if (winp.secondary && !isWeaponShotgun) {
					winp.secondary = false;
					aimingDownSight = false;
					player.SetWeaponInput(winp);
					activeNet->SendWeaponInput(winp);
					// sync secondary input to prevent ADS from persisting after reload
					if (isToggleADSMode)
						weapInput.secondary = winp.secondary;
					//actualWeapInput.secondary = winp.secondary;
				}

				weapon.Reload();
				activeNet->SendReload();
			}

			// is the selected tool no longer usable (ex. out of ammo)?
			if (!player.IsToolSelectable(player.GetTool())) {
				// release mouse buttons before auto-switching tools
				winp.primary = false;
				winp.secondary = false;
				aimingDownSight = false;
				player.SetWeaponInput(winp);
				activeNet->SendWeaponInput(winp);
				weapInput = winp;
				//actualWeapInput = winp;

				// select another tool
				Player::ToolType t = player.GetTool();
				do {
					switch (t) {
						case Player::ToolSpade: t = Player::ToolGrenade; break;
						case Player::ToolBlock: t = Player::ToolSpade; break;
						case Player::ToolWeapon: t = Player::ToolBlock; break;
						case Player::ToolGrenade: t = Player::ToolWeapon; break;
					}
				} while (!player.IsToolSelectable(t));
				SetSelectedTool(t);
			}

			// send position/orientation updates
			{
				// Once a second is what an internet server accepts: piqueserver drops
				// position updates closer than 0.7s apart. The training course's server takes
				// every one, and simulates you from where it thinks you are, so tell it often.
				float POSITION_UPDATE_RATE =
				  gui::TrainingHost::Get().IsActive() ? 1.0F / 30.0F : 1.0F;
				float ORIENTATION_UPDATE_RATE = 1.0F / 120.0F; // 120/s

				Vector3 curPos = player.GetPosition();
				if (curPos != lastPosSent
					&& time - lastPosSentTime > POSITION_UPDATE_RATE) {
					lastPosSentTime = time;
					lastPosSent = curPos;
					activeNet->SendPosition(curPos);
				}

				Vector3 curFront = player.GetFront();
				if (curFront != lastFrontSent
					&& time - lastOriSentTime > ORIENTATION_UPDATE_RATE) {
					lastOriSentTime = time;
					lastFrontSent = curFront;
					activeNet->SendOrientation(curFront);
				}
			}

			// show block count when building block lines.
			if (player.IsToolBlock() && player.IsBlockCursorDragging()) {
				if (player.IsBlockCursorActive()) {
					int blocks = world->CubeLineCount(player.GetBlockCursorDragPos(),
													  player.GetBlockCursorPos());
					auto msg = _TrN("Client", "{0} block", "{0} blocks", blocks);
					auto type = (blocks > player.GetNumBlocks())
						? AlertType::Warning : AlertType::Notice;
					ShowAlert(msg, type, 0.0F, true);
				} else { // invalid
					auto msg = _Tr("Client", "-- blocks");
					ShowAlert(msg, AlertType::Warning, 0.0F, true);
				}
			}
		}

#pragma mark - IWorldListener Handlers

		void Client::EmitSoundIndicator(Vector3 pos, SoundType type) {
			if (!(IsDemoMode() && staffSpectating))
				return;
			AddLocalEntity(std::make_unique<SoundIndicatorEntity>(*this, pos, type));
		}

		void Client::PlayerObjectSet(int id) {
			missingClientPlayers.erase(id); // set anew: worth trying again
			MakeClientPlayer(id);
		}

		void Client::MakeClientPlayer(int id) {
			if (id < 0)
				return;
			if (static_cast<std::size_t>(id) >= clientPlayers.size())
				clientPlayers.resize(static_cast<std::size_t>(id) + 1);
			if (clientPlayers[id])
				clientPlayers[id] = nullptr;

			stmp::optional<Player&> p = world->GetPlayer(id);
			if (!p)
				return;
			// A skin script that fails must not leave a player in the world with
			// nothing to draw it: everything that draws players takes one for
			// granted. Logged, and tried again by `EnsureClientPlayers`.
			try {
				clientPlayers[id] = Handle<ClientPlayer>::New(*p, *this);
			} catch (const std::exception& ex) {
				SPLog("[!] Cannot make the view of player #%d (%s): %s", id,
				      p->GetName().c_str(), ex.what());
			}
		}

		void Client::EnsureClientPlayers() {
			if (!world)
				return;
			const std::size_t slots = world->GetNumPlayerSlots();
			if (clientPlayers.size() < slots)
				clientPlayers.resize(slots);
			for (std::size_t i = 0; i < slots; i++) {
				if (clientPlayers[i] || !world->GetPlayer(static_cast<unsigned int>(i)))
					continue;
				// A player whose view is missing: made now, so it is drawn (a Mac
				// crashed drawing such a player). Tried once until the player is set
				// again (a respawn tries anew), so a skin that always fails is not
				// built and logged every frame.
				if (!missingClientPlayers.insert(static_cast<int>(i)).second)
					continue;
				SPLog("[!] Player #%d is in the world without a view; making it now",
				      static_cast<int>(i));
				MakeClientPlayer(static_cast<int>(i));
			}
		}

		void Client::PlayerJumped(spades::client::Player& p) {
			SPADES_MARK_FUNCTION();

			if (!IsMuted()) {
				const int playerId = p.GetId();
				const auto& origin = p.GetOrigin();

				Handle<IAudioChunk> c = p.GetWade()
					? audioDevice->RegisterSound("Sounds/Player/WaterJump.opus")
					: audioDevice->RegisterSound("Sounds/Player/Jump.opus");
				audioDevice->Play(c.GetPointerOrNull(), origin, AudioParam());

				// register sound
				if (!IsPlayerInFirstPerson(playerId))
					EmitSoundIndicator(origin, SoundType::Movement);

				// register minimap sound
				if (IsPlayerBeingFollowed(playerId))
					soundFeedbackIndicators.push_back({2.0F, 32.0F});
			}
		}

		void Client::PlayerLanded(spades::client::Player& p, bool hurt) {
			SPADES_MARK_FUNCTION();

			if (!IsMuted()) {
				const int playerId = p.GetId();
				const auto& origin = p.GetOrigin();

				Handle<IAudioChunk> c = p.GetWade()
					? audioDevice->RegisterSound("Sounds/Player/WaterLand.opus")
					: audioDevice->RegisterSound("Sounds/Player/Land.opus");
				audioDevice->Play(c.GetPointerOrNull(), origin, AudioParam());

				if (hurt) {
					c = audioDevice->RegisterSound("Sounds/Player/FallHurt.opus");
					audioDevice->Play(c.GetPointerOrNull(), origin, AudioParam());
				}

				// register sound
				if (!IsPlayerInFirstPerson(playerId))
					EmitSoundIndicator(origin, SoundType::Movement);

				// register minimap sound
				if (IsPlayerBeingFollowed(playerId))
					soundFeedbackIndicators.push_back({3.0F, 48.0F});
			}
		}

		void Client::PlayerMadeFootstep(spades::client::Player& p) {
			SPADES_MARK_FUNCTION();

			static constexpr std::array<const char*, 4> snds = {
			  "Sounds/Player/Footstep1.opus", "Sounds/Player/Footstep2.opus",
			  "Sounds/Player/Footstep3.opus", "Sounds/Player/Footstep4.opus"
			};
			static constexpr std::array<const char*, 4> wsnds = {
			  "Sounds/Player/Wade1.opus", "Sounds/Player/Wade2.opus",
			  "Sounds/Player/Wade3.opus", "Sounds/Player/Wade4.opus"
			};
			static constexpr std::array<const char*, 6> rsnds = {
			  "Sounds/Player/Run1.opus", "Sounds/Player/Run2.opus", "Sounds/Player/Run3.opus",
			  "Sounds/Player/Run4.opus", "Sounds/Player/Run5.opus", "Sounds/Player/Run6.opus"
			};

			if (!IsMuted()) {
				const int playerId = p.GetId();
				const auto& origin = p.GetOrigin();

				bool isFollowing = IsPlayerBeingFollowed(playerId);
				bool isFirstPerson = IsPlayerInFirstPerson(playerId);

				float sprintState = clientPlayers[playerId]
					? clientPlayers[playerId]->GetSprintState() : 0.0F;

				Handle<IAudioChunk> c =
				  audioDevice->RegisterSound(SampleRandomElement(p.GetWade() ? wsnds : snds));
				audioDevice->Play(c.GetPointerOrNull(), origin, AudioParam());

				// register sound
				if (!isFirstPerson)
					EmitSoundIndicator(origin, SoundType::Movement);

				// register minimap sound
				if (isFollowing)
					soundFeedbackIndicators.push_back({3.0F, 32.0F});

				if (sprintState > 0.5F && !p.GetWade()) {
					AudioParam param;
					param.volume *= sprintState;
					c = audioDevice->RegisterSound(SampleRandomElement(rsnds));
					audioDevice->Play(c.GetPointerOrNull(), origin, param);

					// register sound
					if (!isFirstPerson)
						EmitSoundIndicator(origin, SoundType::Movement);

					// register minimap sound
					if (isFollowing)
						soundFeedbackIndicators.push_back({3.0F, 32.0F});
				}
			}
		}

		void Client::PlayerFiredWeapon(spades::client::Player& p) {
			SPADES_MARK_FUNCTION();

			const int playerId = p.GetId();

			// cancel ADS on fire (except for SMG)
			if (p.IsLocalPlayer() && cg_autoUnscope
				&& p.GetWeaponType() != SMG_WEAPON && p.IsZoomed()) {
				weapInput.secondary = false;
				aimingDownSight = false;
			}

			if (IsPlayerInFirstPerson(playerId)) {
				localFireVibrationTime = time;
				if (p.IsLocalPlayer()) {
					// A shot's kick, by how hard the gun kicks; braced in two
					// hands the off hand feels it too.
					float amp = 0.7F, len = 0.05F;
					switch (p.GetWeaponType()) {
						case SHOTGUN_WEAPON: amp = 1.0F, len = 0.09F; break;
						case SMG_WEAPON: amp = 0.5F, len = 0.035F; break;
						default: amp = 0.85F, len = 0.07F; break;
					}
					VRPulse(VRToolHand(), amp, len, VRHapticShape::Kick);
					if (vrRig.twoHanded)
						VRPulse(1 - VRToolHand(), amp * 0.5F, len, VRHapticShape::Kick);
				}
			} else {
				// register sound
				EmitSoundIndicator(p.GetEye(), SoundType::Action);
			}

			// register minimap sound
			if (IsPlayerBeingFollowed(playerId))
				soundFeedbackIndicators.push_back({3.0F, 0.0F, true});

			clientPlayers.at(playerId)->FiredWeapon();
		}

		void Client::PlayerEjectedBrass(spades::client::Player& p) {
			SPADES_MARK_FUNCTION();

			if (!cg_ejectBrass)
				return;

			clientPlayers.at(p.GetId())->EjectedBrass();
		}

		void Client::PlayerDryFiredWeapon(spades::client::Player& p) {
			SPADES_MARK_FUNCTION();

			if (!IsMuted()) {
				Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Weapons/DryFire.opus");
				if (IsPlayerInFirstPerson(p.GetId())) {
					audioDevice->PlayLocal(c.GetPointerOrNull(),
						MakeVector3(0.4F, -0.3F, 0.5F), AudioParam());
				} else {
					audioDevice->Play(c.GetPointerOrNull(),
						p.GetEye()
						+ p.GetFront() * 0.5F
						- p.GetUp() * 0.3F
						+ p.GetRight() * 0.4F,
					AudioParam());
				}
			}
		}

		void Client::PlayerReloadingWeapon(spades::client::Player& p) {
			SPADES_MARK_FUNCTION();

			const int playerId = p.GetId();

			// register sound
			if (!IsPlayerInFirstPerson(playerId))
				EmitSoundIndicator(p.GetEye()
					+ p.GetFront() * 0.4F
					- p.GetUp() * -0.3F
					+ p.GetRight() * 0.5F,
					SoundType::Action);

			// register minimap sound
			if (IsPlayerBeingFollowed(playerId))
				soundFeedbackIndicators.push_back({4.0F, 32.0F});

			clientPlayers.at(playerId)->ReloadingWeapon();
		}

		void Client::PlayerAbortedReload(spades::client::Player& p, float progress) {
			SPADES_MARK_FUNCTION();

			if (ClientPlayer* cp = clientPlayers.at(p.GetId()).GetPointerOrNull())
				cp->ReloadAborted(progress);
		}

		void Client::PlayerReloadedWeapon(spades::client::Player& p) {
			SPADES_MARK_FUNCTION();

			const int playerId = p.GetId();

			// register sound
			if (!IsPlayerInFirstPerson(playerId))
				EmitSoundIndicator(p.GetEye()
					+ p.GetFront() * 0.4F
					- p.GetUp() * -0.3F
					+ p.GetRight() * 0.5F,
					SoundType::Action);

			// register minimap sound
			if (IsPlayerBeingFollowed(playerId))
				soundFeedbackIndicators.push_back({4.0F, 32.0F});

			clientPlayers.at(playerId)->ReloadedWeapon();
		}

		void Client::PlayerChangedTool(spades::client::Player& p) {
			SPADES_MARK_FUNCTION();

			if (p.IsLocalPlayer())
				return; // played by ClientPlayer::Update

			if (!IsMuted()) {
				const int playerId = p.GetId();
				const auto& origin = p.GetEye()
						+ p.GetFront() * 0.5F
						- p.GetUp() * 0.3F
						+ p.GetRight() * 0.4F;
				Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Weapons/Switch.opus");
				audioDevice->Play(c.GetPointerOrNull(), origin, AudioParam());

				// register sound
				if (!IsPlayerInFirstPerson(playerId))
					EmitSoundIndicator(origin, SoundType::Action);

				// register minimap sound
				if (IsPlayerBeingFollowed(playerId))
					soundFeedbackIndicators.push_back({2.0F, 24.0F});
			}
		}

		void Client::PlayerRestocked(spades::client::Player& p) {
			if (!IsMuted()) {
				Handle<IAudioChunk> c;
				if (IsPlayerInFirstPerson(p.GetId())) {
					c = audioDevice->RegisterSound("Sounds/Weapons/RestockLocal.opus");
					audioDevice->PlayLocal(c.GetPointerOrNull(),
						MakeVector3(0.4F, -0.3F, 0.5F), AudioParam());
				} else {
					const auto& origin = p.GetEye()
						+ p.GetFront() * 0.5F
						- p.GetUp() * 0.3F
						+ p.GetRight() * 0.4F;
					c = audioDevice->RegisterSound("Sounds/Weapons/Restock.opus");
					audioDevice->Play(c.GetPointerOrNull(), origin, AudioParam());

					// register sound
					EmitSoundIndicator(origin, SoundType::Action);
				}

				// register minimap sound indicator
				if (IsPlayerBeingFollowed(p.GetId()))
					soundFeedbackIndicators.push_back({2.0F, 24.0F});
			}
		}

		void Client::PlayerPulledGrenadePin(spades::client::Player& p) {
			SPADES_MARK_FUNCTION();

			if (!IsMuted()) {
				// The RPG's cook is a raised tube and a closed sight, not
				// a pulled pin: the dress pak's own raise sample speaks.
				const bool rocket = p.IsLocalPlayer() && WeaponDressTierFor(4) >= 1;
				// RegisterSound takes its path as a plain C string, so the
				// dress's own path is said through the string's own word.
				const std::string raised =
					WeaponDressPath(4, "Sounds/Weapons/Rifle/RaiseLocal.opus");
				Handle<IAudioChunk> c =
					audioDevice->RegisterSound(rocket
						? raised.c_str()
						: "Sounds/Weapons/Grenade/Fire.opus");
				if (IsPlayerInFirstPerson(p.GetId())) {
					audioDevice->PlayLocal(c.GetPointerOrNull(),
						MakeVector3(0.4F, -0.3F, 0.5F), AudioParam());
				} else {
					const auto& origin = p.GetEye()
						+ p.GetFront() * 0.9F
						- p.GetUp() * 0.2F
						+ p.GetRight() * 0.3F;
					audioDevice->Play(c.GetPointerOrNull(), origin, AudioParam());

					// register sound
					EmitSoundIndicator(origin, SoundType::Action);
				}

				// register minimap sound
				if (IsPlayerBeingFollowed(p.GetId()))
					soundFeedbackIndicators.push_back({2.0F, 64.0F});
			}
		}

		void Client::PlayerThrewGrenade(spades::client::Player& p,
			stmp::optional<const Grenade&> g) {
			SPADES_MARK_FUNCTION();

			if (g && p.IsLocalPlayer()) {
				activeNet->SendGrenade(*g);
				// A fuse below zero is the RPG's rocket: the word is
				// already on the wire, and the flying round is drawn
				// here. The throw's own sound stays in the tube: the
				// skin plays the launch, the rocket its flight.
				if (g->GetFuse() < 0.0F) {
					Handle<IAudioChunk> woosh;
					if (!IsMuted())
						woosh = audioDevice->RegisterSound(
							"WeaponMods/GrenadeRPG/Sounds/Weapons/Rifle/woosh.opus");
					AddLocalEntity(stmp::make_unique<RocketEntity>(
						*this, IsMuted() ? nullptr : audioDevice.GetPointerOrNull(),
						std::move(woosh), g->GetPosition(),
						g->GetVelocity().Normalize()));
					return;
				}
			}

			if (!IsMuted()) {
				Handle<IAudioChunk> c =
					audioDevice->RegisterSound("Sounds/Weapons/Grenade/Throw.opus");
				if (IsPlayerInFirstPerson(p.GetId())) {
					audioDevice->PlayLocal(c.GetPointerOrNull(),
						MakeVector3(0.4F, 0.1F, 0.3F), AudioParam());
				} else {
					const auto& origin = p.GetEye()
						+ p.GetFront() * 0.9F
						- p.GetUp() * 0.2F
						+ p.GetRight() * 0.3F;
					audioDevice->Play(c.GetPointerOrNull(), origin, AudioParam());

					// register sound
					EmitSoundIndicator(origin, SoundType::Action);
				}

				// register minimap sound
				if (IsPlayerBeingFollowed(p.GetId()))
					soundFeedbackIndicators.push_back({2.0F, 48.0F});
			}
		}

		void Client::PlayerMissedSpade(spades::client::Player& p) {
			SPADES_MARK_FUNCTION();

			if (!IsMuted()) {
				const std::string missSound = p.IsLocalPlayer()
					? WeaponDressPath(3, "Sounds/Weapons/Spade/Miss.opus")
					: "Sounds/Weapons/Spade/Miss.opus";
				Handle<IAudioChunk> c =
					audioDevice->RegisterSound(missSound.c_str());
				if (IsPlayerInFirstPerson(p.GetId())) {
					audioDevice->PlayLocal(c.GetPointerOrNull(),
						MakeVector3(0.2F, -0.1F, 0.7F), AudioParam());
				} else {
					const auto& origin = p.GetEye()
						+ p.GetFront() * 0.9F
						- p.GetUp() * 1.25F;
					audioDevice->Play(c.GetPointerOrNull(), origin, AudioParam());

					// register sound
					EmitSoundIndicator(origin, SoundType::Action);
				}

				// register minimap sound
				if (IsPlayerBeingFollowed(p.GetId()))
					soundFeedbackIndicators.push_back({2.0F, 24.0F});
			}
		}

		void Client::PlayerHitBlockWithSpade(spades::client::Player& p, Vector3 hitPos,
											 IntVector3 blockPos, IntVector3 normal) {
			SPADES_MARK_FUNCTION();

			bool isFirstPerson = IsPlayerInFirstPerson(p.GetId());
			if (isFirstPerson && p.IsLocalPlayer())
				VRPulse(VRToolHand(), 0.45F, 0.04F);
			if (isFirstPerson)
				localFireVibrationTime = time;

			if (blockPos.z >= 63) {
				const auto& shiftedHitPos = hitPos + (MakeVector3(normal) * 0.05F);
				BulletHitWaterSurface(shiftedHitPos);

				// TODO: use a better sound
				if (!IsMuted()) {
					Handle<IAudioChunk> c =
					  audioDevice->RegisterSound("Sounds/Weapons/Impacts/Water2.opus");
					AudioParam param;
					param.volume = 2.0F;
					param.pitch = 0.9F + SampleRandomFloat() * 0.2F;
					audioDevice->Play(c.GetPointerOrNull(), shiftedHitPos, param);

					// register sound
					if (!isFirstPerson)
						EmitSoundIndicator(shiftedHitPos, SoundType::Action);

					// register minimap sound
					if (IsPlayerBeingFollowed(p.GetId()))
						soundFeedbackIndicators.push_back({2.0F, 0.0F, true});
				}
			} else {
				const auto& blockCenter = MakeVector3(blockPos) + 0.5F;
				const auto& shiftedHitPos = blockCenter + (MakeVector3(normal) * 0.6F);

				uint32_t col = map->GetColor(blockPos.x, blockPos.y, blockPos.z);

				// apply block darkening
				int health = col >> 24;
				uint32_t f = (std::max(health, 32) << 8) / 100;
				col = DarkenColor(col, f);

				col = map->GetColorJit(col); // randomize color
				EmitBlockFragments(shiftedHitPos, IntVectorFromColor(col));

				const char* blockStock = "Sounds/Weapons/Spade/HitBlock.opus";
				const std::string blockSound = p.IsLocalPlayer()
					? WeaponDressPath(3, blockStock)
					: std::string(blockStock);
				if (!IsMuted()) {
					Handle<IAudioChunk> c =
					  audioDevice->RegisterSound(blockSound.c_str());
					audioDevice->Play(c.GetPointerOrNull(), shiftedHitPos, AudioParam());

					// register sound
					if (!isFirstPerson)
						EmitSoundIndicator(shiftedHitPos, SoundType::Action);

					// register minimap sound
					if (IsPlayerBeingFollowed(p.GetId()))
						soundFeedbackIndicators.push_back({2.0F, 0.0F, true});
				}
			}
		}

		void Client::SpawnGunProp(Player& p) {
			const char* modelName = nullptr;

			// longest side of the item in world units (blocks), independent of the
			// voxel resolution of the model
			float targetSize = 1.5F;
			switch (p.GetWeaponType()) {
				case RIFLE_WEAPON:
					targetSize = 1.75F;
					modelName = "Models/Weapons/Rifle/Weapon.kv6";
					break;
				case SMG_WEAPON:
					modelName = "Models/Weapons/SMG/Weapon.kv6";
					break;
				case SHOTGUN_WEAPON:
					modelName = "Models/Weapons/Shotgun/Weapon.kv6";
					break;
				default: break;
			}
			if (!modelName)
				return;

			Handle<IModel> model = renderer->RegisterModel(modelName);

			// derive the scale from the model's size so every model ends up the same size
			const AABB3 bounds = model->GetBoundingBox();
			const Vector3 modelSize = bounds.max - bounds.min;
			const float longestSide = std::max(modelSize.x, std::max(modelSize.y, modelSize.z));
			if (longestSide <= 0.0F)
				return;
			const float scale = targetSize / longestSide;

			Handle<IAudioChunk> bounce = audioDevice->RegisterSound("Sounds/Misc/BlockBounce.opus");

			Vector3 color = ConvertColorRGB(p.GetColor());

			// start where the tool is held
			const Vector3 right = p.GetRight();
			const Vector3 front = p.GetFront();
			const Vector3 up = p.GetUp();
			const Vector3 pos = p.GetEye() + front * 0.9F - up * 0.35F + right * 0.4F;
			const Matrix4 mat = Matrix4::FromAxis(-right, front, -up, pos);

			// add player momentum, plus a small random toss upwards
			Vector3 vel = p.GetVelocity() * 32.0F;
			vel.x += (SampleRandomFloat() - SampleRandomFloat()) * 2.0F;
			vel.y += (SampleRandomFloat() - SampleRandomFloat()) * 2.0F;
			vel.z -= 2.0F + SampleRandomFloat() * 2.0F;

			float lifetime = std::max((float)cg_throwWeaponLifetime, 0.1F);
			auto ent = stmp::make_unique<GunProp>(*this,
				model, bounce, color, scale, mat, vel, lifetime);
			AddLocalEntity(std::move(ent));
		}
		
		void Client::PlayerKilledPlayer(spades::client::Player& killer,
			spades::client::Player& victim, KillType kt) {

			// only used in case of KillTypeWeapon
			const auto& weaponType = killer.GetWeaponType();

			const int victimId = victim.GetId();
			const int killerId = killer.GetId();

			const bool isLocalInvolved = killer.IsLocalPlayer() || victim.IsLocalPlayer();

			bool isRevengeKill = false;
			if (killerId != victimId && isLocalInvolved) {
				// check if the victim was dominating before dying
				if (killStreaks[victimId][killerId] >= 4) {
					killStreaks[killerId][victimId] = 1; // start new streak for the killer
					isRevengeKill = true;
				} else {
					killStreaks[killerId][victimId]++; // increment killer streak
				}
				killStreaks[victimId][killerId] = 0; // reset victim streak
			}

			// The local player is dead
			if (victim.IsLocalPlayer()) {
				lastAliveTime = time;

				// Back in the hand after the respawn (a tester asked): it used to
				// reset to cg_defaultBlockColor.
				keptBlockColor = victim.GetBlockColor();

				// Numbers not shown yet are for hits the server most likely
				// refused: it had us dead first, when both fired at once.
				damageIndicators.remove_if(
				  [&](const DamageIndicator& d) { return d.showAt > time; });

				// initialize the look-you-are-dead camera
				if (followCameraState.enabled && !staffSpectating) {
					Vector3 o = -victim.GetFront();
					followAndFreeCameraState.yaw = atan2f(o.y, o.x);
					followAndFreeCameraState.pitch = DEG2RAD(30);

					// reset follow camera state
					followCameraState.firstPerson = true;
					followCameraState.enabled = false;
				}

				// play death sound
				// headshot gore: the skull burst sound plays instead
				if (!(kt == KillTypeHeadshot && cg_headshotGore)) {
					Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Player/Death.opus");
					AudioParam param;
					param.volume = cg_deathSoundGain;
					param.pitch = victim.IsZombie() ? 0.5F : 1.0F;
					audioDevice->PlayLocal(c.GetPointerOrNull(), param);
				}

				// reset hit counter
				if (kt == KillTypeClassChange)
					hitStats = HitStats();

				// register local deaths
				curDeaths++;
				if (curStreak > bestStreak)
					bestStreak = curStreak;
				curStreak = 0;
			} else {
				// play hit sound for non local player: see BullethitPlayer
				if (!IsMuted() && (kt == KillTypeWeapon || kt == KillTypeHeadshot)) {
					static constexpr std::array<const char*, 3> snds = {
					  "Sounds/Weapons/Impacts/Flesh1.opus",
					  "Sounds/Weapons/Impacts/Flesh2.opus",
					  "Sounds/Weapons/Impacts/Flesh3.opus"
					};
					Handle<IAudioChunk> c = audioDevice->RegisterSound(SampleRandomElement(snds));

					AudioParam param;
					param.volume = 4.0F;
					audioDevice->Play(c.GetPointerOrNull(), victim.GetEye(), param);
				}

				// play death sound for non local player
				// headshot gore: the skull burst sound plays instead
				if (!IsMuted() && !(kt == KillTypeHeadshot && cg_headshotGore)) {
					Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Player/Death.opus");

					AudioParam param;
					param.pitch = victim.IsZombie()
						? (0.55F + 0.2F * SampleRandomFloat())
						: (0.9F + 0.2F * SampleRandomFloat());
					param.referenceDistance = 5.0F;
					audioDevice->Play(c.GetPointerOrNull(), victim.GetEye(), param);
				}

				// register local kills
				if (killer.IsLocalPlayer()) {
					curKills++;
					curStreak++;

					// Every kill says so (testers asked): the streak sounds start at
					// two, and the hit sound is the same for a hit that kills.
					if (cg_killConfirmSound && !IsMuted()) {
						AudioParam param;
						param.volume = 0.6F;
						param.pitch = 1.25F;
						Handle<IAudioChunk> c =
						  audioDevice->RegisterSound("Sounds/Feedback/Beep2.opus");
						audioDevice->PlayLocal(c.GetPointerOrNull(), param);
					}
					if (IsVRActive())
						VRPulse(VRToolHand(), 0.9F, 0.12F);
					if (kt == KillTypeMelee)
						meleeKills++;
					else if (kt == KillTypeGrenade)
						grenadeKills++;

					if (cg_killSounds && curStreak >= 2) {
						AudioParam param;
						param.pitch = (float)cg_killSoundsPitch;
						param.volume = (float)cg_killSoundsGain;

						int sndIndex = curStreak - 2;
						if (sndIndex < static_cast<int>(killSounds.size())) {
							Handle<IAudioChunk> c = killSounds[sndIndex];
							audioDevice->PlayLocal(c.GetPointerOrNull(), param);
						}
					}
				}
			}

			// create a killfeed message
			std::string s, cause;

			bool killfeedIcons = cg_killfeedIcons;

			// add colored killer name
			s += ChatWindow::TeamColorMessage(killer.GetName(), killer.GetTeamId());

			switch (kt) {
				case KillTypeWeapon:
					switch (weaponType) {
						case RIFLE_WEAPON: cause += _Tr("Client", "Rifle"); break;
						case SMG_WEAPON: cause += _Tr("Client", "SMG"); break;
						case SHOTGUN_WEAPON: cause += _Tr("Client", "Shotgun"); break;
						default: SPUnreachable();
					}
					break;
				case KillTypeFall: cause += _Tr("Client", "Fall"); break;
				case KillTypeMelee: cause += _Tr("Client", "Melee"); break;
				case KillTypeGrenade: cause += _Tr("Client", "Grenade"); break;
				case KillTypeHeadshot: cause += _Tr("Client", "Headshot"); break;
				case KillTypeTeamChange: cause += _Tr("Client", "Team Change"); break;
				case KillTypeClassChange: cause += _Tr("Client", "Weapon Change"); break;
				default: cause += "???"; break;
			}

			// add cause of death
			s += " ";
			if (killfeedIcons) {
				std::string killImg;
				if (killerId != victimId && (kt == KillTypeWeapon || kt == KillTypeHeadshot)) {
					bool isZoomed = killer.IsLocalPlayer() ? lastHitWasScoped : killer.GetWeaponInput().secondary;
					bool isAirborne = killer.IsLocalPlayer() ? lastHitWasAirborne : !killer.IsOnGroundOrWade();
					if (isAirborne) // air shots
						killImg += ChatWindow::KillImage(7);
					killImg += ChatWindow::KillImage(KillTypeWeapon, weaponType);
					if (!isZoomed) // nonscoped shots
						killImg += ChatWindow::KillImage(8);
					if (kt == KillTypeHeadshot)
						killImg += ChatWindow::KillImage(KillTypeHeadshot);
				} else {
					killImg += ChatWindow::KillImage(kt, weaponType);
				}

				if (killerId != victimId && killer.IsTeammate(victim))
					s += ChatWindow::ColoredMessage(killImg, MsgColorFriendlyFire);
				else
					s += killImg;
			} else {
				s += "[";
				if (killerId != victimId && killer.IsTeammate(victim))
					s += ChatWindow::ColoredMessage(cause, MsgColorFriendlyFire);
				else if (isLocalInvolved)
					s += ChatWindow::ColoredMessage(cause, MsgColorGray);
				else
					s += cause;
				s += "]";
			}
			s += " ";

			if (killerId != victimId) {
				// add colored victim name
				s += ChatWindow::TeamColorMessage(victim.GetName(), victim.GetTeamId());

				// add domination indicator
				if (cg_killfeedStreaks && isLocalInvolved) {
					const int killerStreak = killStreaks[killerId][victimId];
					if (isRevengeKill || killerStreak >= 2) {
						s += " ";
						if (isRevengeKill) {
							if (killfeedIcons) {
								s += ChatWindow::KillImage(10);
							} else {
								s += "(";
								s += ChatWindow::ColoredMessage(_Tr("Client", "Revenge!"), MsgColorYellow);
								s += ")";
							}
						} else if (killerStreak >= 4) {
							if (killfeedIcons) {
								s += ChatWindow::KillImage(9);
							} else {
								s += "(";
								s += ChatWindow::ColoredMessage(_Tr("Client", "Dominating!"), MsgColorYellow);
								s += ")";
							}
						} else {
							s += "(x" + ToString(killerStreak) + ")";
						}
					}
				}

				// add horizontal distance
				if (cg_killfeedDistance && (kt == KillTypeWeapon || kt == KillTypeHeadshot)) {
					float dist = (killer.GetEye() - victim.GetEye()).GetLength2D();
					int idist = std::max(1, static_cast<int>(roundf(dist)));
					s += " (" + ToString(idist) + "m)";
				}
			}

			// add extra time for local events
			float killFadeTime = cg_killfeedFadeTime;
			if (isLocalInvolved)
				killFadeTime += 5.0F;

			killfeedWindow->AddMessage(s, killFadeTime);

			// log to netlog
			if (killerId != victimId) {
				NetLog("%s (%s) [%s] %s (%s)", killer.GetName().c_str(),
					   killer.GetTeamName().c_str(), cause.c_str(),
					   victim.GetName().c_str(), victim.GetTeamName().c_str());
			} else {
				NetLog("%s (%s) [%s]", killer.GetName().c_str(),
					killer.GetTeamName().c_str(), cause.c_str());
			}

			// show big message if local player is involved
			if (killerId != victimId && isLocalInvolved) {
				std::string msg = "";
				if (victim.IsLocalPlayer()) {
					msg = _Tr("Client", "You were killed by {0}", killer.GetName());
				} else if (cg_centerMessage == 2) {
					msg = _Tr("Client", "You have killed {0}", victim.GetName());
				}

				if (!msg.empty())
					centerMessageView->AddMessage(msg);
			}

			// don't spawn blood/ragdolls for spectators
			if (victim.IsSpectator())
				return;

			// emit blood (also for local player)
			// FIXME: emiting blood for either
			// client-side or server-side hit?
			switch (kt) {
				case KillTypeGrenade:
				case KillTypeHeadshot:
				case KillTypeMelee:
				case KillTypeWeapon: Bleed(victim.GetEye()); break;
				default: break;
			}

			if (cg_throwWeapon && victim.IsToolWeapon())
				SpawnGunProp(victim);

			// headshot gore: burst the skull into flying chunks
			if (kt == KillTypeHeadshot && cg_headshotGore) {
				Vector3 dir;
				if (killerId != victimId) {
					dir = (victim.GetPosition() - killer.GetPosition()).Normalize();
				} else {
					// suicide: straight-up geyser (the z axis points down)
					dir = MakeVector3(0, 0, -1);
				}
				AddLocalEntity(stmp::make_unique<HeadBurstEntity>(*this, victim.GetEye(), dir));
			}

				// An explosion in this mode takes the whole body apart: the
			// four limbs fly with fat chunks of the rest, and no ragdoll
			// stands in for the torso and the head it blew away.
			const bool bodyBurst = kt == KillTypeGrenade &&
			                       GetStoreState().received &&
			                       (bool)cg_bodyBurstGore;
			if (bodyBurst) {
				Vector3 dir;
				if (killerId != victimId) {
					dir = (victim.GetPosition() - killer.GetPosition()).Normalize();
				} else {
					// the boomer dies on its own blast: a straight-up geyser
					dir = MakeVector3(0, 0, -1);
				}
				AddLocalEntity(stmp::make_unique<BodyBurstEntity>(
				  *this, victim, victim.GetOrigin() + MakeVector3(0, 0, -0.9F),
				  dir, &playerOutfits));
			}

		// create ragdoll corpse
			if (cg_ragdoll && !bodyBurst) {
				auto corp = stmp::make_unique<Corpse>(*renderer, *map, victim, isChristmasOn, &playerOutfits);

				// skull burst: hide the ragdoll's head
				if (kt == KillTypeHeadshot && cg_headshotGore)
					corp->SetHeadless();

				if (kt == KillTypeGrenade) {
					corp->AddImpulse(MakeVector3(0, 0, -4.0F - SampleRandomFloat() * 4.0F));
				} else if (killerId != victimId) {
					Vector3 dir = victim.GetPosition() - killer.GetPosition();
					dir = dir.Normalize();

					if (kt == KillTypeMelee) {
						dir *= 6.0F;
					} else {
						switch (weaponType) {
							case SMG_WEAPON: dir *= 2.8F; break;
							case SHOTGUN_WEAPON: dir *= 4.5F; break;
							default: dir *= 3.5F; break;
						}
					}

					// add extra head impulse if its a headshot or melee kill
					if (kt == KillTypeHeadshot || kt == KillTypeMelee)
						corp->AddHeadImpulse(dir * 4.0F);

					if (!victim.IsLocalPlayer() && cg_corpseDisableGravity) {
						dir *= 2.0F;
						corp->AddImpulse(MakeVector3(0, 0, -2.0F));
					}

					corp->AddImpulse(dir);
				}
				corp->AddImpulse(victim.GetVelocity() * 32.0F);

				if (victim.IsLocalPlayer())
					lastLocalCorpse = corp.get();

				corpses.emplace_back(std::move(corp));
				RemoveCorpses();
			}
		}

		void Client::BulletHitPlayer(spades::client::Player& hurtPlayer, HitType type,
									 spades::Vector3 hitPos, spades::client::Player& by,
									 std::unique_ptr<IBulletHitScanState>& stateCell) {
			SPADES_MARK_FUNCTION();

			SPAssert(type != HitTypeBlock);

			const bool byLocalPlayer = by.IsLocalPlayer();
			const bool isMeleeHit = type == HitTypeMelee;

			// spatter blood
			if ((int)cg_blood >= 2) {
				Vector3 dir = by.GetEye() - hitPos;
				float distSqr = dir.GetSquaredLength();
				dir = dir.Normalize();

				float frontSpeed = 8.0F;
				float backSpeed = 0.0F;

				if (isMeleeHit) { // Blunt
					frontSpeed = 1.5F;
				} else {
					switch (by.GetWeaponType()) {
						case RIFLE_WEAPON: // Penetrating
							frontSpeed = 1.0F;
							backSpeed = 21.0F;
							break;
						case SMG_WEAPON: { // Penetrating
							float rnd = 20.0F * SampleRandomFloat();
							if (distSqr < rnd * rnd) {
								frontSpeed = 1.0F;
								backSpeed = 12.0F;
							}
						} break;
						default: break;
					}
				}

				if (frontSpeed > 0.0F)
					bloodMarks->Spatter(hitPos, dir * frontSpeed, byLocalPlayer);
				if (backSpeed > 0.0F)
					bloodMarks->Spatter(hitPos, dir * -backSpeed, byLocalPlayer);
			}

			// don't spawn blood when in firstperson view
			int focusedPlayerId = GetCameraTargetPlayerId();
			bool byCameraPlayer = focusedPlayerId == by.GetId();
			bool isFirstPerson = IsFirstPerson(GetCameraMode()) && focusedPlayerId == hurtPlayer.GetId();
			if (!isFirstPerson)
				Bleed(hitPos, byCameraPlayer);

			if (hurtPlayer.IsLocalPlayer()) {
				// don't play hit sound now;
				// local bullet impact sound is
				// played by checking the decrease of HP
				return;
			}

			// This function gets called for each pellet. We want to play these sounds no more than
			// once for each instance of firing. `BulletHitScanState`, stored in `stateCell`, tells
			// whether we have played each sound for the current firing session.
			struct BulletHitScanState : IBulletHitScanState {
				bool hasPlayedNormalHitSound = false;
				bool hasPlayedHeadshotSound = false;
				 std::unordered_map<int, DamageIndicator*> indicatorByPlayer;
			};

			if (!stateCell)
				stateCell = stmp::make_unique<BulletHitScanState>();

			auto& hitScanState = dynamic_cast<BulletHitScanState&>(*stateCell);

			if (!hitScanState.hasPlayedNormalHitSound) {
				Handle<IAudioChunk> c;
				AudioParam param;

				const char* meleeStock = "Sounds/Weapons/Spade/HitPlayer.opus";
				const std::string meleeSound = isMeleeHit && byLocalPlayer
					? WeaponDressPath(3, meleeStock)
					: std::string(meleeStock);

				if (!IsMuted()) {
					if (isMeleeHit) {
						c = audioDevice->RegisterSound(meleeSound.c_str());
						audioDevice->Play(c.GetPointerOrNull(), hitPos, param);
					} else {
						static constexpr std::array<const char*, 3> snds = {
						  "Sounds/Weapons/Impacts/Flesh1.opus",
						  "Sounds/Weapons/Impacts/Flesh2.opus",
						  "Sounds/Weapons/Impacts/Flesh3.opus"
						};
						c = audioDevice->RegisterSound(SampleRandomElement(snds));
						param.volume = 4.0F;
						audioDevice->Play(c.GetPointerOrNull(), hitPos, param);
					}
				}

				if (byLocalPlayer && type != HitTypeHead) {
					c = audioDevice->RegisterSound("Sounds/Feedback/HitFeedback.opus");
					param.volume = cg_hitFeedbackSoundGain;
					audioDevice->PlayLocal(c.GetPointerOrNull(), param);
				}

				hitScanState.hasPlayedNormalHitSound = true;
			}

			if (byLocalPlayer) {
				activeNet->SendHit(hurtPlayer.GetId(), type);

				// register bullet hits
				if (!isMeleeHit)
					weaponStats.hits[by.GetWeaponType()]++;

				// A server that reports the damage it applied is the only source of
				// the numbers, so the client stops predicting its own. Predicted hits
				// on a player add up to one number per shot, so the pellets of a
				// shotgun blast show their total; `DamageMarkerReceived` does the same
				// for the server's numbers. Not for teammates: with friendly fire off
				// (pyspades' default, and the protocol does not say) they take nothing,
				// as the grenade's numbers already knew.
				if ((bool)cg_damageIndicators && !isMeleeHit &&
				    !activeNet->ServerReportsDamage() &&
				    (!by.IsTeammate(hurtPlayer) || world->IsModeFFA())) {
					int dmg = by.GetWeapon().GetDamage(type);
					auto& indicator = hitScanState.indicatorByPlayer[hurtPlayer.GetId()];
					if (indicator) {
						indicator->Accumulate(dmg, time);
					} else {
						DamageIndicator damages = DamageIndicator::Make(
						  hurtPlayer.GetId(), dmg, hitPos, time, true);
						damages.showAt = time + DamageIndicatorDelay();
						damageIndicators.push_back(damages);
						indicator = &damageIndicators.back();
					}
				}

				if ((bool)cg_hitLog) {
					char buf[32];
					std::string str;

					// add hurt player name and distance
					float dist = (by.GetEye() - hurtPlayer.GetEye()).GetLength();
					snprintf(buf, sizeof(buf), "%.1f", dist);
					str += _Tr("Client", "You hit {0} from: {1} blocks ",
						hurtPlayer.GetName(), std::string(buf));

					// add delta time since last hit
					if ((int)cg_hitLog >= 2) {
						float dt = world->GetTime() - lastHitTime;
						if (dt <= 0.0F) {
							str += "dT: NA ";
						} else {
							if (dt > 1.0F)
								snprintf(buf, sizeof(buf), "dT: %.0fs ", dt);
							else
								snprintf(buf, sizeof(buf), "dT: %dms ", (int)(dt * 1000));
							str += buf;
						}
					}

					// add body part
					str += "[";
					switch (type) {
						case HitTypeTorso: str += _Tr("Client", "TORSO"); break;
						case HitTypeArms: str += _Tr("Client", "ARMS"); break;
						case HitTypeLegs: str += _Tr("Client", "LEGS"); break;
						case HitTypeMelee: str += _Tr("Client", "MELEE"); break;
						default: str += _Tr("Client", "HEAD"); break;
					}
					str += "]";

					// add hit count
					if (!isMeleeHit) {
						int hits = 0;
						switch (type) {
							case HitTypeTorso: hits = ++hitStats.numBodyHits; break;
							case HitTypeHead: hits = ++hitStats.numHeadHits; break;
							case HitTypeArms:
							case HitTypeLegs: hits = ++hitStats.numLimbHits; break;
							default: break;
						}
						str += " (" + ToString(hits) + ")";
					}

					scriptedUI->RecordChatLog(str);
					chatWindow->AddMessage(str);
				}

				if (!hitScanState.hasPlayedHeadshotSound && type == HitTypeHead) {
					Handle<IAudioChunk> c =
					  audioDevice->RegisterSound("Sounds/Feedback/HeadshotFeedback.opus");
					AudioParam param;
					param.volume = cg_headshotFeedbackSoundGain;
					audioDevice->PlayLocal(c.GetPointerOrNull(), param);

					hitScanState.hasPlayedHeadshotSound = true;
				}

				hitFeedbackIconState = 1.0F;
				hitFeedbackFriendly = by.IsTeammate(hurtPlayer);
				lastHitTime = world->GetTime();
				lastHitWasScoped = by.IsZoomed();
				lastHitWasAirborne = !by.IsOnGroundOrWade();
			}
		}

		void Client::BulletNearPlayer(spades::client::Player& by) {
			SPADES_MARK_FUNCTION();

			// register near shots
			weaponStats.shots[by.GetWeaponType()]++;
		}

		void Client::BulletHitBlock(Vector3 hitPos, IntVector3 blockPos, IntVector3 normal) {
			SPADES_MARK_FUNCTION();

			static constexpr std::array<const char*, 4> snds = {
			  "Sounds/Weapons/Impacts/Ricochet1.opus", "Sounds/Weapons/Impacts/Ricochet2.opus",
			  "Sounds/Weapons/Impacts/Ricochet3.opus", "Sounds/Weapons/Impacts/Ricochet4.opus"
			};
			static constexpr std::array<const char*, 4> wsnds = {
			  "Sounds/Weapons/Impacts/Water1.opus", "Sounds/Weapons/Impacts/Water2.opus",
			  "Sounds/Weapons/Impacts/Water3.opus", "Sounds/Weapons/Impacts/Water4.opus"
			};

			const auto& shiftedHitPos = hitPos + (MakeVector3(normal) * 0.1F);

			if (blockPos.z >= 63) {
				BulletHitWaterSurface(shiftedHitPos);

				if (!IsMuted()) {
					Handle<IAudioChunk> c = audioDevice->RegisterSound(SampleRandomElement(wsnds));
					AudioParam param;
					param.volume = 2.0F;
					param.pitch = 0.9F + SampleRandomFloat() * 0.2F;
					audioDevice->Play(c.GetPointerOrNull(), shiftedHitPos, param);
				}
			} else {
				uint32_t col = map->GetColor(blockPos.x, blockPos.y, blockPos.z);

				// apply block darkening
				int health = col >> 24;
				uint32_t f = (std::max(health, 32) << 8) / 100;
				col = DarkenColor(col, f);
				col = map->GetColorJit(col); // randomize color

				EmitBlockFragments(shiftedHitPos, IntVectorFromColor(col));

				if (!IsMuted()) {
					Handle<IAudioChunk> c =
					  audioDevice->RegisterSound("Sounds/Weapons/Impacts/Block.opus");
					AudioParam param;
					param.volume = 2.0F;
					audioDevice->Play(c.GetPointerOrNull(), shiftedHitPos, param);

					param.pitch = 0.9F + SampleRandomFloat() * 0.2F;
					c = audioDevice->RegisterSound(SampleRandomElement(snds));
					audioDevice->Play(c.GetPointerOrNull(), shiftedHitPos, param);
				}
			}
		}

		void Client::AddBulletTracer(spades::client::Player& p,
			spades::Vector3 muzzlePos, spades::Vector3 hitPos) {
			SPADES_MARK_FUNCTION();

			int tracersMode = cg_tracers;
			if (tracersMode == 0)
				return;

			// distance cull
			float distSqr = (muzzlePos - lastSceneDef.viewOrigin).GetSquaredLength2D();
			if (distSqr > TRACER_CULL_DIST_SQ)
				return;

			// If disabled, do not display bullet tracers when in firstperson perspective
			bool isFirstPerson = IsPlayerInFirstPerson(p.GetId());
			if (tracersMode == 2 && isFirstPerson)
				return;

			// The line segment containing `muzzlePos` and `hitPos` represents the accurate
			// trajectory of the fired bullet (as far as the game physics is concerned), but
			// displaying it as-is would make it seem like it was fired from a skull gun. Rewrite
			// the starting point with the visual muzzle point of the current weapon skin.
			if (static_cast<std::size_t>(p.GetId()) >= clientPlayers.size() ||
			    !clientPlayers[p.GetId()])
				return;
			Handle<ClientPlayer> clientPlayer = clientPlayers[p.GetId()];
			muzzlePos = isFirstPerson ? clientPlayer->GetMuzzlePositionInFirstPersonView()
									  : clientPlayer->GetMuzzlePosition();

			float vel;
			bool shotgun = false;
			switch (p.GetWeaponType()) {
				case RIFLE_WEAPON: vel = 700.0F; break;
				case SMG_WEAPON: vel = 360.0F; break;
				case SHOTGUN_WEAPON:
					vel = 550.0F;
					shotgun = true;
					break;
				default: vel = 0.0F; break;
			}

			// Not to give the false illusion that the bullets travel slow
			if (isFirstPerson)
				vel *= 2.0F;

			AddLocalEntity(stmp::make_unique<Tracer>(*this, muzzlePos, hitPos, vel, shotgun));
			AddLocalEntity(stmp::make_unique<MapViewTracer>(muzzlePos, hitPos));
		}

		void Client::BlocksFell(std::vector<IntVector3> blocks) {
			SPADES_MARK_FUNCTION();

			if (blocks.empty())
				return;

			const auto& origin = MakeVector3(blocks[0]) + 0.5F;

			Handle<IAudioChunk> c = audioDevice->RegisterSound("Sounds/Misc/BlockBounce.opus");
			AddLocalEntity(stmp::make_unique<FallingBlock>(this, c.GetPointerOrNull(), blocks));

			if (!IsMuted()) {
				c = audioDevice->RegisterSound("Sounds/Misc/BlockFall.opus");
				audioDevice->Play(c.GetPointerOrNull(), origin, AudioParam());
			}
		}

		void Client::GrenadeBounced(const Grenade& g) {
			SPADES_MARK_FUNCTION();

			const auto& origin = g.GetPosition();

			if (!IsMuted() && origin.z < 63.0F) {
				Handle<IAudioChunk> c =
				  audioDevice->RegisterSound("Sounds/Weapons/Grenade/Bounce.opus");
				audioDevice->Play(c.GetPointerOrNull(), origin, AudioParam());
			}
		}

		void Client::GrenadeDroppedIntoWater(const Grenade& g) {
			SPADES_MARK_FUNCTION();

			if (!IsMuted()) {
				Handle<IAudioChunk> c =
				  audioDevice->RegisterSound("Sounds/Weapons/Grenade/DropWater.opus");
				audioDevice->Play(c.GetPointerOrNull(), g.GetPosition(), AudioParam());
			}
		}

		void Client::GrenadeExploded(const Grenade& g) {
			SPADES_MARK_FUNCTION();

			// A grenade flown in a set of its own lands as its spit:
			// the pool the server paints is the whole landing, and
			// the pow of steel would speak for powder that is not
			// there. AddGrenadeToScene flies the same skin.
			const int throwerId = g.GetOwnerId();
			if (throwerId >= 0 &&
			    static_cast<size_t>(throwerId) < clientPlayers.size()) {
				ClientPlayer *thrower =
				  clientPlayers[static_cast<size_t>(throwerId)]
				    .GetPointerOrNull();
				if (thrower) {
					const std::string set = thrower->OutfitFolder();
					if (!set.empty()) {
						static const char *const kPaths[2] = {
						  "Tool/Grenade.kv6", "Grenade/Grenade.kv6"};
						for (const char *part : kPaths) {
							if (FileManager::FileExists((set + part).c_str())) {
								// The spit lands quiet, save the impact sound its
								// own pak laid at Sounds/Weapons/Grenade: the
								// splash belongs to the set as much as the skin.
								// The voice is a plain local ride: a spatial one
								// off a blockface reads muffled at an ear this
								// engine keeps behind its screens, so the fall
								// with distance is held by hand, over the blocks
								// between the ear and the pool - loudly under
								// the eye, a whisper across the field, and never
								// eaten by the walls.
								if (!IsMuted() && FileManager::FileExists(
								      "Sounds/Weapons/Grenade/"
								      "AcidSpitImpact.opus")) {
									Handle<IAudioChunk> c =
									  audioDevice->RegisterSound(
									    "Sounds/Weapons/Grenade/"
									    "AcidSpitImpact.opus");
									const float blocks =
									  (lastSceneDef.viewOrigin - g.GetPosition())
									    .GetLength();
									AudioParam param;
									param.volume =
									  6.0F / (1.0F + blocks / 10.0F);
									audioDevice->PlayLocal(c.GetPointerOrNull(),
									                       param);
								}
								if (cg_spitDebug)
									SPLog("nade of %d landed quiet, a spit",
									      throwerId);
								return; // the spit lands quietly
							}
						}
					}
				}
			}

			const auto& origin = g.GetPosition();

			if (origin.z >= 63.0F) {
				GrenadeExplosionUnderwater(origin);

				if (!IsMuted()) {
					Handle<IAudioChunk> c =
					  audioDevice->RegisterSound("Sounds/Weapons/Grenade/WaterExplode.opus");
					AudioParam param;
					param.volume = 10.0F;
					audioDevice->Play(c.GetPointerOrNull(), origin, param);

					c = audioDevice->RegisterSound("Sounds/Weapons/Grenade/WaterExplodeFar.opus");
					param.volume = 6.0F;
					param.referenceDistance = 10.0F;
					audioDevice->Play(c.GetPointerOrNull(), origin, param);

					c = audioDevice->RegisterSound("Sounds/Weapons/Grenade/WaterExplodeStereo.opus");
					param.volume = 2.0F;
					audioDevice->Play(c.GetPointerOrNull(), origin, param);
				}
			} else {
				GrenadeExplosion(origin);

				if (!IsMuted()) {
					Handle<IAudioChunk> c, cs;
					switch (SampleRandomInt(0, 1)) {
						case 0:
							c = audioDevice->RegisterSound("Sounds/Weapons/Grenade/Explode1.opus");
							cs = audioDevice->RegisterSound("Sounds/Weapons/Grenade/ExplodeStereo1.opus");
							break;
						case 1:
							c = audioDevice->RegisterSound("Sounds/Weapons/Grenade/Explode2.opus");
							cs = audioDevice->RegisterSound("Sounds/Weapons/Grenade/ExplodeStereo2.opus");
							break;
					}

					AudioParam param;
					param.volume = 30.0F;
					param.referenceDistance = 5.0F;
					audioDevice->Play(c.GetPointerOrNull(), origin, param);

					param.referenceDistance = 1.0F;
					audioDevice->Play(cs.GetPointerOrNull(), origin, param);

					c = audioDevice->RegisterSound("Sounds/Weapons/Grenade/ExplodeFar.opus");
					param.volume = 6.0F;
					param.referenceDistance = 40.0F;
					audioDevice->Play(c.GetPointerOrNull(), origin, param);

					c = audioDevice->RegisterSound("Sounds/Weapons/Grenade/ExplodeFarStereo.opus");
					param.referenceDistance = 10.0F;
					audioDevice->Play(c.GetPointerOrNull(), origin, param);

					// debri sound
					c = audioDevice->RegisterSound("Sounds/Weapons/Grenade/Debris.opus");
					param.volume = 5.0F;
					param.referenceDistance = 3.0F;
					IntVector3 outPos;
					Vector3 soundPos = origin;
					if (map->CastRay(soundPos, MakeVector3(0, 0, 1), 8.0F, outPos))
						soundPos.z = (float)outPos.z - 0.2F;
					audioDevice->Play(c.GetPointerOrNull(), soundPos, param);
				}

				// predict grenade hits: always the hitmark, and the damage number only
				// when the server does not report the damage it applied (a predicted
				// value can differ from the server's)
				if ((int)cg_damageIndicators >= 2) {
					stmp::optional<Player&> maybeLocalPlayer = world->GetLocalPlayer();
					if (!maybeLocalPlayer)
						return; // no local player

					Player& localPlayer = maybeLocalPlayer.value();
					if (g.GetOwnerId() != localPlayer.GetId())
						return; // not our grenade

					bool isFFA = world->IsModeFFA();

					for (size_t i = 0; i < world->GetNumPlayerSlots(); i++) {
						auto maybePlayer = world->GetPlayer(static_cast<unsigned int>(i));
						if (!maybePlayer)
							continue;

						Player& player = maybePlayer.value();
						if (player.IsLocalPlayer())
							continue;
						if (!player.IsAlive() || player.IsSpectator())
							continue;

						bool isFriendlyFire = player.IsTeammate(localPlayer) && !isFFA;
						if (isFriendlyFire)
							continue;

						const auto& playerPos = player.GetEye();
						const int dmg = g.GetDamage(playerPos);
						if (dmg <= 0)
							continue;

						Vector3 dir = g.GetPosition() - playerPos;
						const float dist = dir.GetLength();
						dir = dir.Normalize();

						IntVector3 hitPos;
						if (map->CastRay(playerPos, dir, dist, hitPos))
							continue;

						// check if victim is behind a wall
						const auto& eye = lastSceneDef.viewOrigin;
						const auto& toVictim = playerPos - eye;
						const float distToVictim = toVictim.GetLength();
						GameMap::RayCastResult mapResult;
						mapResult = map->CastRay2(eye, toVictim, (int)distToVictim + 1);
						if (mapResult.hit && (mapResult.hitPos - eye).GetLength() < distToVictim)
							continue;

						// add damage number, unless the server reports the damage it
						// applied, which then is the only source of the numbers
						if (!activeNet->ServerReportsDamage()) {
							DamageIndicator indicator = DamageIndicator::Make(
							  player.GetId(), dmg, playerPos, time, false);
							indicator.showAt = time + DamageIndicatorDelay();
							damageIndicators.push_back(indicator);
						}

						// spawn hitmark
						hitFeedbackIconState = 1.0F;
						hitFeedbackFriendly = isFriendlyFire;
					}
				}
			}
		}

		void Client::LocalPlayerBlockAction(spades::IntVector3 v, BlockActionType type) {
			SPADES_MARK_FUNCTION();
			activeNet->SendBlockAction(v, type);
		}
		void Client::LocalPlayerCreatedLineBlock(spades::IntVector3 v1, spades::IntVector3 v2) {
			SPADES_MARK_FUNCTION();
			activeNet->SendBlockLine(v1, v2);
		}

		void Client::LocalPlayerHurt(HurtType type, spades::Vector3 source) {
			SPADES_MARK_FUNCTION();

			VRPulse(-1, 0.9F, 0.15F);

			if (source.GetSquaredLength() < 0.01F) {
				// should this be handled on the server side?
				stmp::optional<Player&> p = world->GetLocalPlayer();
				if (p && p->GetWade() && type != HurtTypeFall)
					ShowAlert(_Tr("Client", "You are taking damage. Find solid ground!"), AlertType::Warning, 1.5F, true);
				return;
			}

			stmp::optional<Player&> p = world->GetLocalPlayer();
			if (!p)
				return;
			Vector3 rel = source - p->GetEye();
			rel.z = 0.0F;
			rel = rel.Normalize();
			hurtRingView->Add(rel);
		}

		void Client::LocalPlayerBuildError(BuildFailureReason reason) {
			SPADES_MARK_FUNCTION();

			switch (reason) {
				case BuildFailureReason::InsufficientBlocks:
					ShowAlert(_Tr("Client", "Insufficient blocks."), AlertType::Error);
					break;
				case BuildFailureReason::InvalidPosition:
					ShowAlert(_Tr("Client", "You cannot place a block there."), AlertType::Error);
					break;
			}
		}
	} // namespace client
} // namespace spades
