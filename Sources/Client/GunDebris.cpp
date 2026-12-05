/*
 Copyright (c) 2026 ZeroSpades developers.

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

#include "GunDebris.h"
#include "Client.h"
#include "GameMap.h"
#include "IAudioDevice.h"
#include "IRenderer.h"
#include "ParticleSpriteEntity.h"
#include "World.h"
#include <Core/Settings.h>

SPADES_SETTING(cg_particles);

namespace spades {
	namespace client {
		static const float kGravity = 32.0F;
		static const float kBuriedProbeHeight = 0.01F; // height above the lowest point used to test for burial
		static const float kBounceCorrection = 0.5F; // fraction of the side alignment applied per ground bounce
		static const float kShrinkSpeed = 3.0F;
		static const float kSettleRate = 8.0F;

		namespace {
			// Rotates the basis of `m` towards the "lying flat" pose.
			// In that pose the local X axis is vertical and the local Y axis is horizontal.
			// `amount` is 0 for no change and 1 for the full alignment.
			Matrix4 AlignToSide(const Matrix4& m, float amount) {
				const Vector3 ax = m.GetAxis(0);
				const Vector3 ay = m.GetAxis(1);
				const Vector3 az = m.GetAxis(2);

				// handedness of the current basis, so the result is never mirrored
				const float hand = (Vector3::Dot(Vector3::Cross(ay, az), ax) >= 0.0F) ? 1.0F : -1.0F;

				// target X: straight down or straight up (whichever is closer)
				const Vector3 tx = MakeVector3(0.0F, 0.0F, (ax.z >= 0.0F) ? 1.0F : -1.0F);

				// target Y: keep the heading, flattened onto the ground plane
				Vector3 ty = MakeVector3(ay.x, ay.y, 0.0F);
				if (ty.GetSquaredLength() < 0.01F) {
					// Y almost vertical, use the local Z axis for the heading instead
					ty = MakeVector3(az.x, az.y, 0.0F);
					if (ty.GetSquaredLength() < 0.0001F)
						ty = MakeVector3(0.0F, 1.0F, 0.0F);
				}
				ty = ty.Normalize();

				// blend the axes and re-orthonormalize them
				const Vector3 x = (ax + (tx - ax) * amount).Normalize();
				Vector3 y = ay + (ty - ay) * amount;
				y = (y - x * Vector3::Dot(y, x)).Normalize();
				const Vector3 z = Vector3::Cross(x, y) * hand;

				return Matrix4::FromAxis(x, y, z, m.GetOrigin());
			}

			// Offset from the origin to the lowest point of the model when it lies flat,
			// that is, when its local X axis is vertical (z points down).
			float LowestPointOffset(const Matrix4& m, const AABB3& box, float scale) {
				return ((m.GetAxis(0).z >= 0.0F) ? box.max.x : -box.min.x) * scale;
			}

			// Moves the origin vertically so the lowest point of the model sits on the ground.
			Matrix4 PlaceOnGround(const Matrix4& m, const AABB3& box, float scale, float groundZ) {
				Vector3 o = m.GetOrigin();
				o.z = groundZ - LowestPointOffset(m, box, scale);
				return Matrix4::FromAxis(m.GetAxis(0), m.GetAxis(1), m.GetAxis(2), o);
			}
		} // namespace

		GunDebris::GunDebris(Client& client, Handle<IModel> model, const Matrix4& initial,
							 const Vector3& velocity, const Params& params)
			: client(client),
			  renderer(client.GetRenderer()),
			  model(model),
			  params(params),
			  box(model->GetBoundingBox()),
			  matrix(initial),
			  time(params.lifeTime),
			  resting(false),
			  groundZ(0.0F),
			  bounceSoundPlayed(false),
			  velocity(velocity) {
			const int rotDir = SampleRandom() & 3; // random initial dir
			rot.x = ((rotDir & 1) ? 1.0F : -1.0F) * params.spinSpeed;
			rot.y = ((rotDir & 2) ? 1.0F : -1.0F) * params.spinSpeed;
		}

		GunDebris::~GunDebris() {}

		GunDebris::Params GunDebris::Params::Prop(Handle<IAudioChunk> bounceSound,
												  const Vector3& color, float scale,
												  float lifeTime) {
			Params params;
			params.scale = scale;
			params.spinSpeed = 1.0F;
			params.bounceDamping = 0.4F;
			params.rotDamping = 0.6F;
			params.lifeTime = lifeTime;
			params.useCustomColor = true;
			params.customColor = color;
			params.bounceSound = bounceSound;
			params.bounceMinImpact = 3.0F;
			return params;
		}

		GunDebris::Params GunDebris::Params::Casing(Handle<IAudioChunk> dropSound,
													Handle<IAudioChunk> waterSound,
													float lifeTime) {
			Params params;
			params.scale = 0.0125F;
			params.spinSpeed = 5.0F;
			params.bounceDamping = 0.46F;
			params.rotDamping = 1.0F;
			params.lifeTime = lifeTime;
			params.bounceSound = dropSound;
			params.bounceMaxDistSqr = CASING_BOUNCE_DIST_SQ;
			params.bounceSoundOnce = true;
			params.waterSound = waterSound;
			params.waterMaxDistSqr = CASING_BOUNCE_DIST_SQ;
			params.waterSplash = true;
			return params;
		}

		void GunDebris::PlayBounceSound(float impact, const Vector3& pos, float distSqr) {
			if (!params.bounceSound || client.IsMuted())
				return;
			if (impact < params.bounceMinImpact || distSqr >= params.bounceMaxDistSqr)
				return;
			if (params.bounceSoundOnce && bounceSoundPlayed)
				return;

			AudioParam param;
			param.referenceDistance = 0.6F;
			client.GetAudioDevice().Play(params.bounceSound.GetPointerOrNull(), pos, param);
			bounceSoundPlayed = true;
		}

		void GunDebris::PlayWaterSound(const Vector3& pos, float distSqr) {
			if (!params.waterSound || client.IsMuted() || distSqr >= params.waterMaxDistSqr)
				return;

			AudioParam param;
			param.referenceDistance = 0.6F;
			param.pitch = 0.9F + SampleRandomFloat() * 0.2F;
			client.GetAudioDevice().Play(params.waterSound.GetPointerOrNull(), pos, param);
		}

		void GunDebris::EmitWaterSplash(const Vector3& pos, float distSqr) {
			if (!params.waterSplash || !cg_particles || distSqr >= params.waterMaxDistSqr)
				return;

			Handle<IImage> img = renderer.RegisterWhiteImage();

			Vector4 col = MakeVector4(1, 1, 1, 0.6F);
			Vector3 pt = pos;
			pt.z = 62.99F;

			int splats = SampleRandomInt(1, 3);
			for (int i = 0; i < splats; i++) {
				auto ent = stmp::make_unique<ParticleSpriteEntity>(client, img, col);
				ent->SetTrajectory(pt,
					MakeVector3(
						SampleRandomFloat() - SampleRandomFloat(),
						SampleRandomFloat() - SampleRandomFloat(),
						-SampleRandomFloat()) * 2.0F, 1.0F, 0.4F
				);
				ent->SetRotation(SampleRandomFloat() * kTwoPi);
				ent->SetRadius(0.1F + SampleRandomFloat() * SampleRandomFloat() * 0.1F);
				ent->SetLifeTime(2.0F, 0.0F, 1.0F);
				client.AddLocalEntity(std::move(ent));
			}
		}

		bool GunDebris::Update(float dt) {
			const float scale = params.scale;

			// the lifetime only runs while the object lies on the ground
			if (resting)
				time -= dt;
			// lifetime over
			if (time <= 0.0F)
				return false;

			const auto& viewOrigin = client.GetLastSceneDef().viewOrigin;
			const float distSqr = (viewOrigin - matrix.GetOrigin()).GetSquaredLength2D();
			if (distSqr > FOG_DISTANCE_SQ)
				return false;

			const Handle<GameMap>& map = client.GetWorld()->GetMap();
			SPAssert(map);

			// buried: push straight up, discarding any downward or sideways motion
			Vector3 probe = matrix.GetOrigin();
			probe.z += LowestPointOffset(matrix, box, scale) - kBuriedProbeHeight;
			const IntVector3 probeLp = probe.Floor();
			if (map->ClipWorld(probeLp.x, probeLp.y, probeLp.z)) {
				if (!resting)
					time -= dt;
				if (time <= 0.0F)
					return false;

				resting = false;
				velocity.x = 0.0F;
				velocity.y = 0.0F;
				velocity.z = std::min(velocity.z, 0.0F);
				matrix = Matrix4::Translate(velocity * dt) * matrix;
				velocity.z -= dt * kGravity * 0.5F;
				return true;
			}

			if (resting) {
				// check that the voxel under the origin still exists
				const IntVector3 restLp = matrix.GetOrigin().Floor();
				if (map->ClipWorld(restLp.x, restLp.y, static_cast<int>(groundZ))) {
					// smoothly lie flat (exponential approach, independent of the frame rate)
					matrix = AlignToSide(matrix, 1.0F - expf(-kSettleRate * dt));

					// keep the lowest point on top of the ground while it settles
					matrix = PlaceOnGround(matrix, box, scale, groundZ);
					return true;
				}

				// the support was destroyed: go back to the physics and fall
				resting = false;
			}

			const Matrix4 lastMat = matrix;

			// the lowest point of the model touches the ground, not the origin
			Vector3 lastLow = lastMat.GetOrigin();
			lastLow.z += LowestPointOffset(matrix, box, scale);

			matrix = matrix * Matrix4::Rotate(MakeVector3(1, 0, 0), rot.x * dt);
			matrix = matrix * Matrix4::Rotate(MakeVector3(0, 1, 0), rot.y * dt);
			matrix = Matrix4::Translate(velocity * dt) * matrix;
			velocity.z += dt * kGravity;

			Vector3 low = matrix.GetOrigin();
			low.z += LowestPointOffset(matrix, box, scale);
			const IntVector3 lp = low.Floor();

			if (lp.z >= 63) { // dropped into water
				PlayWaterSound(lastMat.GetOrigin(), distSqr);
				EmitWaterSplash(matrix.GetOrigin(), distSqr);
				return false;
			}

			if (map->ClipWorld(lp.x, lp.y, lp.z)) { // hit a wall
				const IntVector3 lp2 = lastLow.Floor();
				bool ground = false;
				if (lp.z != lp2.z
					&& ((lp.x == lp2.x && lp.y == lp2.y) || !map->ClipWorld(lp.x, lp.y, lp2.z))) {
					const float impact = fabsf(velocity.z);
					velocity.z = -velocity.z;
					// it only counts as ground when the voxel under the column where the item stays is solid
					if (lp2.z < lp.z && map->ClipWorld(lp2.x, lp2.y, lp.z)) { // ground hit
						ground = true;
						groundZ = static_cast<float>(lp.z); // top face of the solid voxel
						PlayBounceSound(impact, lastMat.GetOrigin(), distSqr);
					}
				} else if (lp.x != lp2.x
					&& ((lp.y == lp2.y && lp.z == lp2.z) || !map->ClipWorld(lp2.x, lp.y, lp.z))) {
					velocity.x = -velocity.x;
				} else if (lp.y != lp2.y
					&& ((lp.x == lp2.x && lp.z == lp2.z) || !map->ClipWorld(lp.x, lp2.y, lp.z))) {
					velocity.y = -velocity.y;
				}

				matrix = lastMat;
				velocity *= params.bounceDamping; // lose energy on every impact
				rot *= params.rotDamping;

				if (ground) {
					// every ground bounce tips the item more towards lying flat
					matrix = AlignToSide(matrix, kBounceCorrection);

					// put the lowest point right on top of the ground
					matrix = PlaceOnGround(matrix, box, scale, groundZ);

					// slow enough: stay there until it expires, the settling is done while resting
					if (velocity.GetSquaredLength() < 1.0F) {
						velocity = MakeVector3(0.0F, 0.0F, 0.0F);
						resting = true;
					}
				}
			}

			return true;
		}

		void GunDebris::Render3D() {
			// shrink during the last moments of the lifetime
			const float shrink = resting ? Clamp(time * kShrinkSpeed, 0.0F, 1.0F) : 1.0F;

			// shrink around the center of the model instead of its origin
			const Vector3 center = (box.min + box.max) * 0.5F;

			// lower the model so the bottom stays on the ground while it shrinks
			const float halfThick = (box.max.x - box.min.x) * 0.5F * params.scale;
			const float drop = halfThick * (1.0F - shrink);

			ModelRenderParam param;
			if (params.useCustomColor)
				param.customColor = params.customColor;
			param.matrix = Matrix4::Translate(0.0F, 0.0F, drop)
				* matrix
				* Matrix4::Translate(center * (params.scale * (1.0F - shrink)))
				* Matrix4::Scale(params.scale * shrink);
			renderer.RenderModel(*model, param);
		}
	} // namespace client
} // namespace spades
