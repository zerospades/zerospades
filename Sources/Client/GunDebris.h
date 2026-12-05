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

#pragma once

#include "IAudioChunk.h"
#include "ILocalEntity.h"
#include "IModel.h"
#include <Core/Math.h>
#include <Core/RefCountedObject.h>

namespace spades {
	namespace client {
		class IRenderer;
		class Client;

		// Base class of the small physical objects that fall, bounce, lie on the ground
		// for a while, shrink and disappear (gun casings, dropped weapons, ...).
		class GunDebris : public ILocalEntity {
		public:
			struct Params {
				float scale = 1.0F;
				float spinSpeed = 1.0F; // angular speed around each axis, in rad/s
				float bounceDamping = 0.5F; // velocity multiplier on every impact
				float rotDamping = 1.0F; // angular speed multiplier on every impact
				float lifeTime = 1.0F; // seconds, only runs while the object lies on the ground
				bool useCustomColor = false;
				Vector3 customColor = MakeVector3(0.0F, 0.0F, 0.0F);

				Handle<IAudioChunk> bounceSound; // played when the object hits the ground
				float bounceMinImpact = 0.0F; // minimum vertical speed to play the bounce sound
				float bounceMaxDistSqr = 1.0E+30F; // max horizontal squared distance to the viewer
				bool bounceSoundOnce = false; // play the bounce sound on the first bounce only

				Handle<IAudioChunk> waterSound; // played when the object falls into the water
				float waterMaxDistSqr = 1.0E+30F; // max horizontal squared distance to the viewer
				bool waterSplash = false; // spawn splash particles when falling into the water

				// params of a dropped weapon
				static Params Prop(Handle<IAudioChunk> bounceSound, const Vector3& color,
								   float scale, float lifeTime);

				// params of an ejected gun casing
				static Params Casing(Handle<IAudioChunk> dropSound,
									 Handle<IAudioChunk> waterSound, float lifeTime);
			};

		private:
			Client& client;
			IRenderer& renderer;
			Handle<IModel> model;
			Params params;
			AABB3 box; // bounding box of the model, cached
			Matrix4 matrix;
			float time; // remaining lifetime, in seconds
			bool resting;
			float groundZ; // z of the surface the item landed on
			bool bounceSoundPlayed;

			void PlayBounceSound(float impact, const Vector3& pos, float distSqr);
			void PlayWaterSound(const Vector3& pos, float distSqr);
			void EmitWaterSplash(const Vector3& pos, float distSqr);

		protected:
			Vector3 velocity;
			Vector2 rot; // angular speed around local X / Y, in rad/s

			Client& GetClient() { return client; }
			IRenderer& GetRenderer() { return renderer; }

		public:
			GunDebris(Client& client, Handle<IModel> model, const Matrix4& initial,
					  const Vector3& velocity, const Params& params);
			~GunDebris();
			bool Update(float dt) override;
			void Render3D() override;
		};
	} // namespace client
} // namespace spades
