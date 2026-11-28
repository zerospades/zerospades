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

#include <algorithm>
#include <utility>
#include <vector>

#include "Client.h"

#include <Core/ConcurrentDispatch.h>
#include <Core/Debug.h>
#include <Core/FileManager.h>
#include <Core/Settings.h>
#include <Core/Strings.h>

#include "BloodMarks.h"
#include "Corpse.h"
#include "CTFGameMode.h"
#include "DaytimeWeather.h"
#include "GameProperties.h"
#include "IGameMode.h"
#include "Player.h"
#include "TCGameMode.h"

#include "ClientPlayer.h"
#include "ILocalEntity.h"
#include "SmokeSpriteEntity.h"

#include "GameMap.h"
#include "Grenade.h"
#include "Weapon.h"
#include "VRState.h"
#include "World.h"

#include "NetClient.h"

DEFINE_SPADES_SETTING(cg_fov, "68");
DEFINE_SPADES_SETTING(cg_horizontalFov, "0");
// A test of the off-centre view a headset eye has, on a monitor (see below).
DEFINE_SPADES_SETTING(r_debugOffCentre, "0");
DEFINE_SPADES_SETTING(cg_classicZoom, "0");
DEFINE_SPADES_SETTING(cg_spectatorZoomScale, "4");
DEFINE_SPADES_SETTING(cg_thirdperson, "0");
DEFINE_SPADES_SETTING(cg_manualFocus, "0");
DEFINE_SPADES_SETTING(cg_depthOfFieldAmount, "1");
DEFINE_SPADES_SETTING(cg_shake, "1");
DEFINE_SPADES_SETTING(cg_debugBlockCursor, "0");
DEFINE_SPADES_SETTING(cg_debugPlayerHitboxes, "0");
// One line and a wire box per flying grenade: the spitball hunt.
DEFINE_SPADES_SETTING(cg_spitDebug, "0");
// The spit rides the arc this many times the size a grenade flies:
// big enough to read across the field, held in the console to tune.
DEFINE_SPADES_SETTING(cg_spitScale, "4");

SPADES_SETTING(cg_ragdoll);
SPADES_SETTING(cg_hurtScreenEffects);
SPADES_SETTING(cg_orientationSmoothing);

namespace spades {
	namespace client {

#pragma mark - Drawing

		ClientCameraMode Client::GetCameraMode() {
			if (!world)
				return ClientCameraMode::None;
			stmp::optional<Player&> maybePlayer = world->GetLocalPlayer();
			if (!maybePlayer) {
				// No local player - demo mode or not joined
				if (IsDemoMode()) {
					// In demo mode, check if we're following a player
					if (followCameraState.enabled) {
						auto followedPlayer = world->GetPlayer(followedPlayerId);
						if (followedPlayer) {
							bool isAlive = followedPlayer->IsAlive();
							if (followCameraState.firstPerson && isAlive)
								return ClientCameraMode::FirstPersonFollow;
							else
								return ClientCameraMode::ThirdPersonFollow;
						}
					}
					return ClientCameraMode::Free;
				}
				return ClientCameraMode::NotJoined;
			}

			Player& p = maybePlayer.value();

			bool localPlayerIsSpectating = p.IsSpectator() || staffSpectating;
			bool isStaff = activeNet->GetGameProperties()->isStaff;

			if (!localPlayerIsSpectating && p.IsAlive()) {
				// There exists an alive (non-spectator) local player
				if (cg_thirdperson && (isStaff || world->GetNumPlayers() <= 1))
					return ClientCameraMode::ThirdPersonLocal;
				return ClientCameraMode::FirstPersonLocal;
			} else {
				// The local player is dead or a spectator
				if (followCameraState.enabled) {
					auto followedPlayer = world->GetPlayer(followedPlayerId);
					bool isAlive = followedPlayer && followedPlayer->IsAlive();
					if (followCameraState.firstPerson && isAlive)
						return ClientCameraMode::FirstPersonFollow;
					else
						return ClientCameraMode::ThirdPersonFollow;
				} else {
					if (localPlayerIsSpectating) {
						return ClientCameraMode::Free;
					} else {
						// Look at your own cadaver!
						return ClientCameraMode::ThirdPersonLocal;
					}
				}
			}
		}

		int Client::GetCameraTargetPlayerId() {
			switch (GetCameraMode()) {
				case ClientCameraMode::None: SPUnreachable();
				case ClientCameraMode::NotJoined:
				case ClientCameraMode::Free:
					SPAssert(world);
					// In demo mode, there's no local player - use followed player or recorded player
					if (IsDemoMode()) {
						if (followedPlayerId >= 0 && world->GetPlayer(followedPlayerId))
							return followedPlayerId;
						return demoNet->GetRecordedLocalPlayerId();
					}
					return world->GetLocalPlayerIndex().value();
				case ClientCameraMode::FirstPersonLocal:
				case ClientCameraMode::ThirdPersonLocal:
					SPAssert(world);
					return world->GetLocalPlayerIndex().value();
				case ClientCameraMode::FirstPersonFollow:
				case ClientCameraMode::ThirdPersonFollow:
					return followedPlayerId;
			}
			SPUnreachable();
		}

		Player& Client::GetCameraTargetPlayer() {
			return world->GetPlayer(GetCameraTargetPlayerId()).value();
		}

		bool Client::IsPlayerInFirstPerson(int playerId) {
			return IsFirstPerson(GetCameraMode()) && GetCameraTargetPlayerId() == playerId;
		}
		bool Client::IsPlayerBeingFollowed(int playerId) {
			return HasTargetPlayer(GetCameraMode()) && GetCameraTargetPlayerId() == playerId;
		}

		float Client::GetLocalFireVibration() {
			float localFireVibration = time - localFireVibrationTime;
			localFireVibration = 1.0F - (localFireVibration / 0.1F);
			localFireVibration = Clamp(localFireVibration, 0.0F, 1.0F);
			return localFireVibration;
		}

		float Client::GetAimDownZoomScale() {
			int playerId = GetCameraTargetPlayerId();
			Player& p = world->GetPlayer(playerId).value();
			if (!p.IsAlive() || !p.IsToolWeapon())
				return 1.0F;

			if (static_cast<std::size_t>(playerId) >= clientPlayers.size() ||
			    !clientPlayers[playerId])
				return 1.0F;
			float aimDownState = clientPlayers[playerId]->GetAimDownState();

			float delta = 0.8F;
			switch (p.GetWeapon().GetWeaponType()) {
				case SMG_WEAPON: delta = 0.8F; break;
				case RIFLE_WEAPON: delta = 1.4F; break;
				case SHOTGUN_WEAPON: delta = 0.4F; break;
			}

			if (cg_classicZoom)
				delta = 1.0F;

			return 1.0F + (3.0F - 2.0F * powf(aimDownState, 1.5F)) * powf(aimDownState, 3.0F) * delta;
		}

		SceneDefinition Client::CreateSceneDefinition() {
			SPADES_MARK_FUNCTION();

			SceneDefinition def;
			def.time = (unsigned int)(time * 1000.0F);
			def.denyCameraBlur = true;
			def.zFar = 160.0F;

			// Limit the range of cg_fov
			// (note: comparsion with a NaN always results in false)
			if (!((float)cg_fov < 110.0F))
				cg_fov = 110.0F;
			if (!((float)cg_fov > 45.0F))
				cg_fov = 45.0F;

			if (world) {
				IntVector3 fogColor = world->GetFogColor();
				renderer->SetFogColor(ConvertColorRGB(fogColor));

				// Without a time of day the scene keeps its default, full daylight.
				if (stmp::optional<TimeOfDay> timeOfDay = activeNet->GetTimeOfDay()) {
					def.sunlight = GetSunlight(*timeOfDay);
					def.daylight = GetDaylight(*timeOfDay);
				}

				int shakeLevel = cg_shake;

				auto& freeState = freeCameraState;
				auto& sharedState = followAndFreeCameraState;

				float roll = 0.0F;
				float scale = 1.0F;
				float vibPitch = 0.0F;
				float vibYaw = 0.0F;

				float sw = renderer->ScreenWidth();
				float sh = renderer->ScreenHeight();
				float ratio = (sw / sh);
				float fov = DEG2RAD(cg_fov);

				if (cg_horizontalFov) {
					def.fovX = fov;
					def.fovY = 2.0F * atanf(tanf(def.fovX * 0.5F) / ratio);
				} else {
					def.fovY = fov;
					def.fovX = 2.0F * atanf(tanf(def.fovY * 0.5F) * ratio);
				}

				def.blurVignette = 0.0F;

				// Asked here, before a single model is submitted, because the renderer
				// decides whether to run the x-ray pass at all from the scene it is
				// given rather than from what turns up in it.
				def.allowPlayerXRay = HasRevealedPlayers();

				auto cameraMode = GetCameraMode();
				switch (cameraMode) {
					case ClientCameraMode::None: SPUnreachable();
					case ClientCameraMode::NotJoined: {
						// get highest solid block at map's center
						if (map) {
							IntVector3 mapPos;
							mapPos.x = map->Width() / 2;
							mapPos.y = map->Height() / 2;
							mapPos.z = map->GetTop(mapPos.x, mapPos.y) - map->Depth();

							def.viewOrigin.x = static_cast<float>(mapPos.x);
							def.viewOrigin.y = static_cast<float>(mapPos.y);
							def.viewOrigin.z = static_cast<float>(mapPos.z);
						} else {
							// Map not loaded yet, use default position
							def.viewOrigin = MakeVector3(256.0F, 256.0F, 5.0F);
						}
						def.viewAxis[0] = MakeVector3(1, 0, 0);
						def.viewAxis[1] = MakeVector3(0, -1, 0);
						def.viewAxis[2] = MakeVector3(0, 0, 1);

						def.zNear = 0.05F;
						def.skipWorld = !map;
						break;
					}
					case ClientCameraMode::FirstPersonLocal:
					case ClientCameraMode::FirstPersonFollow: {
						int playerId = GetCameraTargetPlayerId();
						Player& p = world->GetPlayer(playerId).value();
						Handle<ClientPlayer> clientPlayer = clientPlayers[playerId];

						Matrix4 eyeMatrix = clientPlayer->GetEyeMatrix();
						def.viewOrigin = eyeMatrix.GetOrigin();
						def.viewAxis[0] = -eyeMatrix.GetAxis(0);
						def.viewAxis[1] = -eyeMatrix.GetAxis(2);
						def.viewAxis[2] = eyeMatrix.GetAxis(1);

						if (shakeLevel >= 1) {
							float fireVib = GetLocalFireVibration();
							fireVib *= fireVib;

							if (p.IsToolSpade())
								fireVib *= 0.4F;

							roll += (SampleRandomFloat() - SampleRandomFloat()) * 0.03F * fireVib;
							scale += SampleRandomFloat() * 0.04F * fireVib;
							vibPitch += fireVib * (1.0F - fireVib) * 0.01F;
							vibYaw += sinf(fireVib * kTwoPi) * 0.001F;

							def.radialBlur += fireVib * 0.05F;

							// sprint bob
							{
								float sp = SmoothStep(clientPlayer->GetSprintState());
								float vel2D = p.GetVelocity().GetSquaredLength2D();
								sp *= std::min(1.0F, (vel2D * 5.0F) / 0.1F);

								float walkPrg = p.GetWalkAnimationProgress();
								float walkAng = walkPrg * kTwoPi;

								vibYaw += sinf(walkAng) * 0.01F * sp;
								roll -= sinf(walkAng) * 0.005F * sp;

								float per = cosf(walkAng);
								per = per * per;
								per *= per;
								per *= per;
								vibPitch += per * 0.01F * sp;

								if (shakeLevel >= 2) {
									vibYaw += coherentNoiseSamplers[0].Sample(walkPrg * 2.5F) * 0.005F * sp;
									vibPitch += coherentNoiseSamplers[1].Sample(walkPrg * 2.5F) * 0.01F * sp;
									roll += coherentNoiseSamplers[2].Sample(walkPrg * 2.5F) * 0.008F * sp;
									scale += 0.1F * sp;
								}
							}
						}

						// hurt effect. Not in a headset: the whole view losing its
						// colour and blurring at each hit made testers sick
						if (cg_hurtScreenEffects && !IsVRFrameActive()) {
							float hpper = p.GetHealth() / 100.0F;
							float timeSinceLastHurt = time - lastHurtTime;
							if (time >= lastHurtTime && timeSinceLastHurt < 0.15F) {
								float per = 1.0F - (timeSinceLastHurt / 0.15F);
								per *= 0.5F - hpper * 0.3F;
								def.blurVignette += per * 6.0F;
							}
							if (time >= lastHurtTime && timeSinceLastHurt < 0.2F) {
								float per = 1.0F - (timeSinceLastHurt / 0.2F);
								per *= 0.5F - hpper * 0.3F;
								def.saturation *= std::max(0.0F, 1.0F - per * 4.0F);
							}
						}

						// apply ADS zoom
						float zoomState = clientPlayer->GetAimDownState();
						float zoomScale = GetAimDownZoomScale();
						scale /= zoomScale;

						// DoF when doing ADS
						float per = zoomState;
						per *= per * per;
						def.depthOfFieldFocalLength = per * 13.0F + 0.054F;

						// for 1st view, camera blur can be used
						def.denyCameraBlur = false;

						// update initial floating camera pos
						freeState.position = def.viewOrigin;
						freeState.velocity = MakeVector3(0, 0, 0);

						// update initial floating camera angle
						Vector3 o = -def.viewAxis[2];
						sharedState.yaw = atan2f(o.y, o.x);
						sharedState.pitch = -atan2f(o.z, o.GetLength2D());
						break;
					}
					case ClientCameraMode::ThirdPersonLocal:
					case ClientCameraMode::ThirdPersonFollow: {
						Player& player = GetCameraTargetPlayer();

						Vector3 center = player.GetEye();
						if (!player.IsAlive()) {
							if (player.IsLocalPlayer() && lastLocalCorpse && cg_ragdoll)
								center = lastLocalCorpse->GetCenter();

							center.z -= 2.25F;
						}

						IntVector3 lp = center.Floor();
						if (map->IsSolidWrapped(lp.x, lp.y, lp.z)) {
							float z = center.z;
							while (z > center.z - 5.0F) {
								if (!map->IsSolidWrapped(lp.x, lp.y, (int)floorf(z))) {
									center.z = z;
									break;
								} else {
									z--;
								}
							}
						}

						float distance = 5.0F;
						if (player.IsLocalPlayer()
							&& !player.IsSpectator()
							&& !player.IsAlive()) { // deathcam.
							float timeSinceDeath = time - lastAliveTime;
							distance -= 3.0F * expf(-timeSinceDeath * 1.0F);
						}

						Vector3 eye = center;
						eye.x += cosf(sharedState.pitch) * cosf(sharedState.yaw) * distance;
						eye.y += cosf(sharedState.pitch) * sinf(sharedState.yaw) * distance;
						eye.z -= sinf(sharedState.pitch) * distance;

						// Prevent the camera from being behind a wall
						const Vector3 dir = eye - center;
						const Vector3 normDir = dir.Normalize();

						GameMap::RayCastResult res = map->CastRay2(center, normDir, 16);
						if (res.hit && !res.startSolid) {
							float dist = (res.hitPos - center).GetLength();
							float curDist = dir.GetLength();
							dist -= 0.3F; // near clip plane
							if (curDist > dist) {
								float diff = curDist - dist;
								eye += -normDir * diff;
							}
						}

						Vector3 front = -normDir;
						Vector3 up = {0, 0, -1};

						def.viewOrigin = eye;
						def.viewAxis[0] = -Vector3::Cross(up, front).Normalize();
						def.viewAxis[1] = -Vector3::Cross(front, def.viewAxis[0]);
						def.viewAxis[2] = front;

						// Update initial floating camera pos
						freeState.position = def.viewOrigin;
						freeState.velocity = MakeVector3(0, 0, 0);
						break;
					}
					case ClientCameraMode::Free: {
						// spectator view (noclip view)
						Vector3 center = freeState.position;
						Vector3 front;
						Vector3 up = {0, 0, -1};

						front.x = cosf(sharedState.pitch) * -cosf(sharedState.yaw);
						front.y = cosf(sharedState.pitch) * -sinf(sharedState.yaw);
						front.z = sinf(sharedState.pitch);

						def.viewOrigin = center;
						def.viewAxis[0] = -Vector3::Cross(up, front).Normalize();
						def.viewAxis[1] = -Vector3::Cross(front, def.viewAxis[0]);
						def.viewAxis[2] = front;

						// apply spectator zoom
						float zoomState = spectatorZoomState;
						float zoomScale = cg_spectatorZoomScale;
						scale /= Mix(1.0F, zoomScale, SmoothStep(zoomState));

						// DoF when zooming
						float per = zoomState;
						per *= per * per;
						def.depthOfFieldFocalLength = per * 13.0F + 0.054F;

						def.denyCameraBlur = false;
						break;
					}
				}

				// Add vibration effects
				if (shakeLevel >= 1) {
					float nadeVib = grenadeVibration;
					if (nadeVib > 0.0F) {
						nadeVib *= 10.0F;
						if (nadeVib > 1.0F)
							nadeVib = 1.0F;
						roll += (SampleRandomFloat() - SampleRandomFloat()) * 0.2F * nadeVib;
						vibPitch += (SampleRandomFloat() - SampleRandomFloat()) * 0.1F * nadeVib;
						vibYaw += (SampleRandomFloat() - SampleRandomFloat()) * 0.1F * nadeVib;
						scale -= (SampleRandomFloat() - SampleRandomFloat()) * 0.1F * nadeVib;

						def.radialBlur += nadeVib * 0.1F;
					}
				}

				if (shakeLevel >= 2) {
					float nadeVib = grenadeVibrationSlow;
					if (nadeVib > 0.0F) {
						nadeVib *= 4.0F;
						if (nadeVib > 1.0F)
							nadeVib = 1.0F;
						nadeVib *= nadeVib;

						roll += coherentNoiseSamplers[0].Sample(time * 8.0F) * 0.2F * nadeVib;
						vibPitch += coherentNoiseSamplers[1].Sample(time * 12.0F) * 0.1F * nadeVib;
						vibYaw += coherentNoiseSamplers[2].Sample(time * 11.0F) * 0.1F * nadeVib;
					}
				}

				// Add roll / scale
				{
					Vector3 right = def.viewAxis[0];
					Vector3 up = def.viewAxis[1];

					def.viewAxis[0] = right * cosf(roll) - up * sinf(roll);
					def.viewAxis[1] = up * cosf(roll) + right * sinf(roll);

					def.fovX = 2.0F * atanf(tanf(def.fovX * 0.5F) * scale);
					def.fovY = 2.0F * atanf(tanf(def.fovY * 0.5F) * scale);
				}

				// Add pitch (up/down)
				{
					Vector3 u = def.viewAxis[1];
					Vector3 v = def.viewAxis[2];

					def.viewAxis[1] = u * cosf(vibPitch) - v * sinf(vibPitch);
					def.viewAxis[2] = v * cosf(vibPitch) + u * sinf(vibPitch);
				}

				// Add yaw (left/right)
				{
					Vector3 u = def.viewAxis[0];
					Vector3 v = def.viewAxis[2];

					def.viewAxis[0] = u * cosf(vibYaw) - v * sinf(vibYaw);
					def.viewAxis[2] = v * cosf(vibYaw) + u * sinf(vibYaw);
				}

				// Need to move the far plane because there's no vertical fog
				if (def.viewOrigin.z < 0.0F)
					def.zFar -= def.viewOrigin.z;

				if ((bool)cg_manualFocus) {
					// Depth of field is manually controlled
					def.depthOfFieldNearBlurStrength = def.depthOfFieldFarBlurStrength =
					  0.5F * (float)cg_depthOfFieldAmount;
					def.depthOfFieldFocalLength = focalLength;
				} else {
					def.depthOfFieldNearBlurStrength = cg_depthOfFieldAmount;
					def.depthOfFieldFarBlurStrength = 0.0F;
				}

				def.zNear = 0.05F;
				def.skipWorld = false;
			} else {
				// `cameraMode` is local to the has-world branch above; query it again
				// here (GetCameraMode() returns None when there's no world). Without
				// this, debug builds fail to compile (SPAssert references it).
				SPAssert(GetCameraMode() == ClientCameraMode::None);

				// Let there be darkness
				def.viewOrigin = MakeVector3(0, 0, 0);
				def.viewAxis[0] = MakeVector3(1, 0, 0);
				def.viewAxis[1] = MakeVector3(0, 0, -1);
				def.viewAxis[2] = MakeVector3(0, 0, 1);

				def.fovY = def.fovX = 0.0F;

				def.zNear = 0.05F;
				def.skipWorld = true;

				renderer->SetFogColor(MakeVector3(0, 0, 0));
			}

			SPAssert(!def.viewOrigin.IsNaN());

			def.radialBlur = std::min(def.radialBlur, 1.0F);

			// r_debugOffCentre s: draw the monitor's view off-centre, its left edge
			// moved a fraction s of the way to the middle, the way a headset eye's
			// view is not centred. At 1 the picture is the right half of the usual
			// one stretched over the window; anything that still assumes a centred
			// view (fog, water, sky, culling) shows up as a mismatch with that half.
			if ((float)r_debugOffCentre > 0.0F && def.fovX > 0.0F && def.fovY > 0.0F &&
			    !IsVRFrameActive()) {
				const float s = std::min((float)r_debugOffCentre, 1.0F);
				const float tx = std::tan(def.fovX * 0.5F), ty = std::tan(def.fovY * 0.5F);
				def.asymmetric = true;
				def.tangents = FovTangents{-tx * (1.0F - s), tx, -ty, ty};
			}

			// In a headset the view is the head's, whatever the camera mode picked
			// above; only its position is kept.
			ApplyVRToSceneDefinition(def, GetCameraMode());

			return def;
		}

		void Client::AddGrenadeToScene(Grenade& g) {
			SPADES_MARK_FUNCTION();

			if (g.GetPosition().z > 63.0F)
				return; // work-around for water refraction problem

			Handle<IModel> model = renderer->RegisterModel("Models/Weapons/Grenade/Grenade.kv6");
			const float usualScale = 0.03F;
			float scale = usualScale;
			const char *skinSaid = "the usual skin";
			// Whether this flight is a spit drawn in its own skin, whose
			// ride is painted in green below.
			bool spitFlight = false;
			// A thrower drawn in a model set of its own flies its set
			// grenade too. The file the set lays out for the held one
			// stands here as well (Tool/Grenade.kv6, or the own
			// Grenade/Grenade.kv6), the usual one when the set keeps
			// none: the green sets spit their skin flying.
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
						Handle<IModel> own;
						for (const char *part : kPaths) {
							const std::string path = set + part;
							if (FileManager::FileExists(path.c_str())) {
								own = renderer->RegisterModel(path.c_str());
								break;
							}
						}
							if (own) {
								model = own;
								skinSaid = "the set skin";
								spitFlight = true;
								// The spit flies big enough to read
								// across the field: the set skin
								// rides the size the console says,
								// grenades of nobody in a set
								// keeping their own.
								const float said =
								  (float)cg_spitScale;
								if (said > 0.0F)
									scale = usualScale * said;
							}
					}
				}
			}

			// A spit is a flight off the other side as well, not one a pak
			// has to spell: any throw of the enemy team paints its ride,
			// and the skin alone keeps the model and the size it draws. A
			// watcher with no team of their own stands with the defenders,
			// that the rides keep their green for any eye that watches.
			if (!spitFlight && throwerId >= 0 &&
			    static_cast<size_t>(throwerId) < world->GetNumPlayerSlots()) {
				auto th = world->GetPlayer(static_cast<unsigned int>(throwerId));
				if (th) {
					int localTeam = 0;
					if (auto lp = world->GetLocalPlayer())
						localTeam = lp->GetTeamId();
					spitFlight = th->GetTeamId() != localTeam;
				}
			}

			// Move the grenade slightly so that it doesn't look like sinking in the ground.
			// It lies on its side when resting, so lift it by the radius of the model.
			const AABB3 box = model->GetBoundingBox();
			const float scale = 0.03F;
			const float radius = std::max(box.max.x, -box.min.x) * scale;
			Vector3 position = g.GetPosition();
			position.z -= radius;

			ModelRenderParam param;
			param.matrix = Matrix4::Translate(position);
			param.matrix = param.matrix * g.GetOrientation().ToRotationMatrix();
			param.matrix = param.matrix * Matrix4::Scale(scale);
			renderer->RenderModel(*model, param);

			// The spit paints its ride in green: a puff of smoke about the
			// size of the blob itself rides each stretch of the flight,
			// born where the blob flew, swelling and thinning fast, so the
			// line reads without a lid of haze left hanging over it.
			if (spitFlight) {
				if (spitTrailTold != &g) {
					spitTrailTold = &g;
					NetLog("[Spit trail] thrower %d rides as %s from "
					       "(%.1f, %.1f, %.1f)",
					       throwerId, skinSaid, g.GetPosition().x,
					       g.GetPosition().y, g.GetPosition().z);
				}
				if (GetTime() >= nextTrailPuff) {
					nextTrailPuff = GetTime() + 0.05F;
					auto ent = stmp::make_unique<SmokeSpriteEntity>(
					  *this, MakeVector4(0.1F, 1.0F, 0.1F, 0.85F), 60.0F,
					  SmokeSpriteEntity::Type::Steady);
					Vector3 at = position;
					at.x += (SampleRandomFloat() - 0.5F) * 0.2F;
					at.y += (SampleRandomFloat() - 0.5F) * 0.2F;
					ent->SetTrajectory(
					  at,
					  MakeVector3((SampleRandomFloat() - 0.5F) * 0.8F,
					              (SampleRandomFloat() - 0.5F) * 0.8F,
					              -0.4F - SampleRandomFloat() * 0.5F),
					  0.92F, 0.0F);
					ent->SetRotation(SampleRandomFloat() * kTwoPi);
					ent->SetRadius(0.45F + SampleRandomFloat() * 0.15F,
					              1.8F, 1.0F);
					ent->SetLifeTime(0.45F + SampleRandomFloat() * 0.25F,
					                 0.04F, 0.35F);
					ent->SetBlockHitAction(BlockHitAction::Ignore);
					AddLocalEntity(std::move(ent));
				}
			}

			// While cg_spitDebug rides, a wire box the size of a block rides
			// the grenade each frame, and the first frame of a flight says
			// its thrower, its place and its skin aloud: a box seen on the
			// screen with nothing drawn inside it questions the skin alone,
			// and a box never seen questions the flight the wire carries.
			if (cg_spitDebug) {
				static const Grenade *lastFlight = nullptr;
				const Vector3 probePos = g.GetPosition();
				if (lastFlight != &g) {
					lastFlight = &g;
					SPLog("nade of %d drawn at %.2f, %.2f, %.2f, %s",
					      throwerId, probePos.x, probePos.y, probePos.z,
					      skinSaid);
				}
				AddDebugObjectToScene(
				  AABB3(probePos.x - 0.5F, probePos.y - 0.5F,
				        probePos.z - 0.5F, 1, 1, 1),
				  MakeVector4(1, 0, 1, 1));
			}
		}

		void Client::AddDebugObjectToScene(const spades::OBB3& obb, const Vector4& color) {
			const auto& m = obb.m;
			Vector3 v[2][2][2];
			v[0][0][0] = (m * MakeVector3(0, 0, 0)).GetXYZ();
			v[0][0][1] = (m * MakeVector3(0, 0, 1)).GetXYZ();
			v[0][1][0] = (m * MakeVector3(0, 1, 0)).GetXYZ();
			v[0][1][1] = (m * MakeVector3(0, 1, 1)).GetXYZ();
			v[1][0][0] = (m * MakeVector3(1, 0, 0)).GetXYZ();
			v[1][0][1] = (m * MakeVector3(1, 0, 1)).GetXYZ();
			v[1][1][0] = (m * MakeVector3(1, 1, 0)).GetXYZ();
			v[1][1][1] = (m * MakeVector3(1, 1, 1)).GetXYZ();

			renderer->AddDebugLine(v[0][0][0], v[1][0][0], color);
			renderer->AddDebugLine(v[0][0][1], v[1][0][1], color);
			renderer->AddDebugLine(v[0][1][0], v[1][1][0], color);
			renderer->AddDebugLine(v[0][1][1], v[1][1][1], color);

			renderer->AddDebugLine(v[0][0][0], v[0][1][0], color);
			renderer->AddDebugLine(v[0][0][1], v[0][1][1], color);
			renderer->AddDebugLine(v[1][0][0], v[1][1][0], color);
			renderer->AddDebugLine(v[1][0][1], v[1][1][1], color);

			renderer->AddDebugLine(v[0][0][0], v[0][0][1], color);
			renderer->AddDebugLine(v[0][1][0], v[0][1][1], color);
			renderer->AddDebugLine(v[1][0][0], v[1][0][1], color);
			renderer->AddDebugLine(v[1][1][0], v[1][1][1], color);
		}

		void Client::AddMapObjectsToScene() {
			SPADES_MARK_FUNCTION();

			stmp::optional<IGameMode&> mode = world->GetMode();
			if (!mode)
				return;

			Handle<IModel> base = isChristmasOn
				? renderer->RegisterModel("Models/MapObjects/XmasTree.kv6")
				: renderer->RegisterModel("Models/MapObjects/CheckPoint.kv6");
			Handle<IModel> intel = isChristmasOn
				? renderer->RegisterModel("Models/MapObjects/XmasGift.kv6")
				: renderer->RegisterModel("Models/MapObjects/Intel.kv6");

			if (mode->ModeType() == IGameMode::m_CTF) {
				auto& ctf = dynamic_cast<CTFGameMode&>(mode.value());
				for (int tId = 0; tId < 2; tId++) {
					CTFGameMode::Team& team = ctf.GetTeam(tId);

					ModelRenderParam param;
					param.customColor = ConvertColorRGB(world->GetTeamColor(tId));

					// draw both flags
					if (!ctf.GetTeam(1 - tId).hasIntel) {
						param.matrix = Matrix4::Translate(team.flagPos);
						param.matrix = param.matrix * Matrix4::Rotate(MakeVector3(0, 0, 1), time);
						param.matrix = param.matrix * Matrix4::Scale(0.1F);
						renderer->RenderModel(*intel, param);
					}

					// draw base
					param.matrix = Matrix4::Translate(team.basePos);
					if (isChristmasOn) { // cheap trick
						float angle = ((int)time % 4) * kHalfPi;
						param.matrix = param.matrix * Matrix4::Rotate(MakeVector3(0, 0, 1), angle);
					}
					param.matrix = param.matrix * Matrix4::Scale(0.3F);
					renderer->RenderModel(*base, param);

					// add light
					if (isChristmasOn) {
						DynamicLightParam l;
						l.type = DynamicLightTypePoint;
						l.origin = param.matrix.GetOrigin() - MakeVector3(0.0F, 0.0F, 4.0F);
						l.radius = 5.0F;
						l.color = MakeVector3(2.0F, 2.0F, 0.0F);
						l.useLensFlare = true;
						flashDlights.push_back(l);
					}
				}
			} else if (mode->ModeType() == IGameMode::m_TC) {
				auto& tc = dynamic_cast<TCGameMode&>(mode.value());
				for (int i = 0; i < tc.GetNumTerritories(); i++) {
					TCGameMode::Territory& t = tc.GetTerritory(i);
					IntVector3 col = (t.ownerTeamId >= NEUTRAL_TEAM)
									   ? MakeIntVector3(255, 255, 255)
									   : world->GetTeamColor(t.ownerTeamId);

					ModelRenderParam param;
					param.customColor = ConvertColorRGB(col);

					// draw base
					param.matrix = Matrix4::Translate(t.pos);
					param.matrix = param.matrix * Matrix4::Scale(0.3F);
					renderer->RenderModel(*base, param);
				}
			}
		}

		void Client::DrawScene() {
			SPADES_MARK_FUNCTION();

			renderer->StartScene(lastSceneDef);

			if (world) {
				stmp::optional<Player&> maybePlayer = world->GetLocalPlayer();

				// How lit the world around the lamps is: dynamic lights aside, all of it
				// is drawn with the scene's daylight.
				const float ambient = lastSceneDef.daylight;

				// Each player's glare and how strongly it shows, worked out by `AddToScene`
				std::vector<std::pair<float, ClientPlayer*>> glares;

				EnsureClientPlayers();
				for (size_t i = 0; i < world->GetNumPlayerSlots(); i++) {
					// A player whose view could not be made is not drawn.
					if (world->GetPlayer(static_cast<unsigned int>(i)) && i < clientPlayers.size() &&
					    clientPlayers[i]) {
						clientPlayers[i]->AddToScene();
						const float strength = clientPlayers[i]->GetFlashlightGlareStrength();
						if (strength > 0.0F)
							glares.emplace_back(strength, clientPlayers[i].GetPointerOrNull());
					}
				}

				// Only the strongest glares are drawn. Each gives up as much strength as
				// the strongest one left out has, so that the weakest of them fades out
				// as it gets overtaken instead of popping off.
				{
					float cut = 0.0F;
					if (glares.size() > FlashlightGlare::MaxShown) {
						const auto boundary = glares.begin() + FlashlightGlare::MaxShown;
						std::nth_element(glares.begin(), boundary, glares.end(),
						                 [](const std::pair<float, ClientPlayer*>& a,
						                    const std::pair<float, ClientPlayer*>& b) {
							                 return a.first > b.first;
						                 });
						cut = boundary->first;
						glares.erase(boundary, glares.end());
					}
					for (const auto& glare : glares)
						glare.second->AddFlashlightGlareToScene(ambient,
						                                         1.0F - cut / glare.first);
				}

				// Every lit flashlight was offered: light the scene with those that
				// matter most.
				if (map)
					flashlightBudget.Submit(*renderer, *map, lastSceneDef);
				flashlightBudget.Clear();

				for (const auto& nade : world->GetAllGrenades())
					AddGrenadeToScene(*nade);

				for (const auto& c : corpses) {
					if ((c->GetCenter() - lastSceneDef.viewOrigin).GetSquaredLength2D() > FOG_DISTANCE_SQ)
						continue;
					c->AddToScene();
				}

				// draw map objects
				AddMapObjectsToScene();

				for (const auto& ent : localEntities)
					ent->Render3D();

				// The ways in, drawn as crumbs wherever the dead are
				// coming from: after the rest, a marker over all of it.
				trails.Draw(*renderer, lastSceneDef.viewOrigin);

				bloodMarks->Draw();

				if (maybePlayer) { // localplayer exists
					Player& p = maybePlayer.value();

					// draw block cursor
					if (p.IsToolBlock() && p.IsReadyToUseTool() && CanLocalPlayerUseTool()) {
						bool blockCursorActive = p.IsBlockCursorActive();
						bool blockCursorDragging = p.IsBlockCursorDragging();

						if (blockCursorActive || blockCursorDragging) {
							std::vector<IntVector3> cells;
							IntVector3 curPos = p.GetBlockCursorPos();
							IntVector3 dragPos = p.GetBlockCursorDragPos();
							if (blockCursorDragging)
								cells = world->CubeLine(dragPos, curPos, 64);
							else
								cells.push_back(curPos);

							int blocks = static_cast<int>(cells.size());
							bool valid = blocks <= p.GetNumBlocks();
							bool active = blockCursorActive && valid;

							// The SW renderer splats a 1x1x1 model as a single screen-aligned square and
							// ignores ghost/opacity, so for the moment we draw the cursor as a wireframe cube.
							bool debugCursor = cg_debugBlockCursor || renderer->IsRendererSW();

							for (const auto& v : cells) {
								const Vector3 blockF = MakeVector3(v);
								const Vector3 color(1.0F, valid, active);

								ModelRenderParam param;
								param.ghost = true;
								param.opacity = active ? 0.5F : 0.25F;
								param.customColor = color;
								param.matrix = Matrix4::Translate(blockF + 0.5F);

								if (debugCursor) {
									AddDebugObjectToScene(
									  AABB3(blockF.x, blockF.y, blockF.z, 1, 1, 1),
									  MakeVector4(color.x, color.y, color.z, 1));
									continue;
								}

								// hide cursor if needed to stop z-fighting
								if (blocks > 2 && map->IsSolid(v.x, v.y, v.z))
									continue;

								renderer->RenderModel(*blockCursorModel, param);
							}
						}
					}
				}

				// draw player hottrack
				// FIXME: don't use debug line
				if (cg_debugPlayerHitboxes) {
					auto hottracked = HotTrackedPlayer();
					if (hottracked) {
						Player& player = std::get<0>(*hottracked);
						hitTag_t tag = std::get<1>(*hottracked);

						Vector4 col = MakeVector4(1, 1, 1, 1);
						Vector4 col2 = ConvertColorRGBA(player.GetColor());

						Player::HitBoxes hb = player.GetHitBoxes(cg_orientationSmoothing); // interpolated
						AddDebugObjectToScene(hb.head, (tag & hit_Head) ? col : col2);
						AddDebugObjectToScene(hb.torso, (tag & hit_Torso) ? col : col2);
						AddDebugObjectToScene(hb.limbs[0], (tag & hit_Legs) ? col : col2);
						AddDebugObjectToScene(hb.limbs[1], (tag & hit_Legs) ? col : col2);
						AddDebugObjectToScene(hb.limbs[2], (tag & hit_Arms) ? col : col2);
					}
				}

				// draw grenade prediction/tracers
				if (IsDemoMode()) {
					const float frameStep = 1.0F / 60.0F;

					Vector4 crossColor = MakeVector4(1, 0, 0, 1);
					auto drawCross = [&](Vector3 p, float size, Vector4 col) {
						renderer->AddDebugLine(Vector3{p.x - size, p.y, p.z},
											   Vector3{p.x + size, p.y, p.z}, col);
						renderer->AddDebugLine(Vector3{p.x, p.y - size, p.z},
											   Vector3{p.x, p.y + size, p.z}, col);
						renderer->AddDebugLine(Vector3{p.x, p.y, p.z - size},
											   Vector3{p.x, p.y, p.z + size}, col);
					};

					// draw trayectory
					if (FollowsNonLocalPlayer(GetCameraMode())) {
						auto cameraPlayer = world->GetPlayer(GetCameraTargetPlayerId());
						if (cameraPlayer) {
							Player& p = cameraPlayer.value();
							if (p.IsAlive() && p.IsToolGrenade() && p.IsReadyToUseTool()) {
								const float fuseTime = 3.0F;
								const float fuse = fuseTime - p.GetGrenadeCookTime();
								const float maxTime = p.IsCookingGrenade() ? fuse : fuseTime;

								const Vector3 dir = p.GetFront();
								const Vector3 muzzle = p.GetEye() + (dir * 0.1F);
								const Vector3 vel = dir + p.GetVelocity();

								Grenade sim(*world, -1, muzzle, vel, fuse);
								Vector3 prev = sim.GetPosition();

								for (float t = 0.0F; t < maxTime; t += frameStep) {
									float dt = std::min(frameStep, maxTime - t);
									int ret = sim.MoveGrenade(dt);
									if (ret == -1) break;

									const Vector3 cur = sim.GetPosition();
									const float progress = std::min(t / fuseTime, 1.0F);
									const float alpha = std::min(progress / 0.1F, 1.0F);
									const Vector4 color = {1.0F, 1.0F, 0.0F, alpha};

									renderer->AddDebugLine(prev, cur, color);
									prev = cur;
								}

								drawCross(prev, 0.2F, crossColor);
							}
						}
					}

					// draw tracers
					for (const auto& [nade, trace] : grenadeTracers) {
						bool alive = trace.fadeTime < 0.0F;
						float fade = alive ? 1.0F : (trace.fadeTime / trace.fadeDuration);
						if (fade <= 0.0F)
							continue;

						int numPositions =	static_cast<int>(trace.positions.size());
						for (int i = 1; i < numPositions; i++) {
							float progress = float(i) / float(numPositions);
							Vector4 color = MakeVector4(trace.color.x, trace.color.y, trace.color.z, progress * fade);
							renderer->AddDebugLine(trace.positions[i - 1], trace.positions[i], color);
						}

						if (alive) {
							const float fuse = nade->GetFuse();
							Grenade sim(*world, -1, nade->GetPosition(), nade->GetVelocity(), fuse);
							Vector3 prev = sim.GetPosition();

							for (float t = 0.0F; t < fuse; t += frameStep) {
								int ret = sim.MoveGrenade(frameStep);
								if (ret == -1) break;
								prev = sim.GetPosition();
							}

							drawCross(prev, 0.2F, crossColor);
						}
					}
				}
			}

			// draw lights (e.g. muzzle fire, grenade explosions, flashlight)
			for (const auto& lights : flashDlights)
				renderer->AddLight(lights);
			flashDlightsOld.clear();
			flashDlightsOld.swap(flashDlights);

			renderer->EndScene();
		}

		void Client::UpdateMatrices() {
			lastViewProjectionScreenMatrix =
				(Matrix4::Scale(renderer->ScreenWidth() * 0.5F, renderer->ScreenHeight() * -0.5F, 1)
					* Matrix4::Translate(1, -1, 1))
				* lastSceneDef.ToOpenGLProjectionMatrix()
				* lastSceneDef.ToViewMatrix();
		}

		bool Client::Project(const spades::Vector3& worldPos, spades::Vector2& scrPos) {
			Vector4 scrHomV = lastViewProjectionScreenMatrix * worldPos;
			if (scrHomV.w <= 0.0F)
				return false;
			scrPos = MakeVector2(scrHomV.x, scrHomV.y) / scrHomV.w;
			return true;
		}
	} // namespace client
} // namespace spades