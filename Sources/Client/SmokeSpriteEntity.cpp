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

#include <cmath>
#include <cstdint>

#include "Client.h"
#include "IImage.h"
#include "IRenderer.h"
#include "SmokeSpriteEntity.h"
#include <Core/Bitmap.h>

namespace spades {
	namespace client {
		namespace {
			// Tuning constants
			constexpr int kSteadyVariants = 8;
			constexpr int kSteadySize = 128;
			constexpr int kExplosionFrames = 15;
			constexpr int kExplosionSize = 64;

			// Radius of the puff relative to half of the image size
			constexpr float kSteadyPuffRadius = 0.7F;
			constexpr float kExplosionPuffRadius = 0.85F;

			// Length of the original explosion sequence, used to keep the same timing
			constexpr float kExplosionSourceFrames = 30.0F;

			IRenderer* lastRenderer = nullptr;
			Handle<IImage> steadyImages[kSteadyVariants];
			Handle<IImage> explosionImages[kExplosionFrames];

			uint32_t HashLattice(int x, int y, uint32_t seed) {
				uint32_t h = static_cast<uint32_t>(x) * 374761393U +
				             static_cast<uint32_t>(y) * 668265263U + seed * 2246822519U;
				h = (h ^ (h >> 13)) * 1274126177U;
				return h ^ (h >> 16);
			}

			float Lattice(int x, int y, uint32_t seed) {
				return static_cast<float>(HashLattice(x, y, seed) & 0xFFFFFFU) / 16777215.0F;
			}

			float ValueNoise(float x, float y, uint32_t seed) {
				int xi = static_cast<int>(floorf(x));
				int yi = static_cast<int>(floorf(y));
				float fx = SmoothStep(x - static_cast<float>(xi));
				float fy = SmoothStep(y - static_cast<float>(yi));
				float a = Lattice(xi, yi, seed), b = Lattice(xi + 1, yi, seed);
				float c = Lattice(xi, yi + 1, seed), d = Lattice(xi + 1, yi + 1, seed);
				return Mix(Mix(a, b, fx), Mix(c, d, fx), fy);
			}

			// Fractal noise made of 4 octaves of value noise
			float Fbm(float x, float y, uint32_t seed) {
				float sum = 0.0F, norm = 0.0F, amp = 0.5F;
				for (uint32_t o = 0; o < 4; o++) {
					sum += ValueNoise(x, y, seed + o * 101U) * amp;
					norm += amp;
					x *= 2.0F;
					y *= 2.0F;
					amp *= 0.5F;
				}
				return sum / norm;
			}

			// Fills a square RGBA image with a soft noisy puff. `opacity` and `brightness`
			// scale its alpha and color so a series of images can fade over time.
			void FillPuff(uint32_t* pixels, int size, uint32_t seed, float radius, float opacity, float brightness) {
				for (int y = 0; y < size; y++) {
					for (int x = 0; x < size; x++) {
						float u = (static_cast<float>(x) + 0.5F) / static_cast<float>(size) * 2.0F - 1.0F;
						float v = (static_cast<float>(y) + 0.5F) / static_cast<float>(size) * 2.0F - 1.0F;

						// Low frequency noise warps the silhouette so it is not a perfect circle
						float warp = Fbm(u * 1.6F + 20.0F, v * 1.6F + 20.0F, seed + 555U);
						float r = sqrtf(u * u + v * v) / radius * (1.25F - 0.5F * warp);

						float edge = 1.0F - SmoothStep(Clamp(Ramp(r, 0.2F, 1.0F), 0.0F, 1.0F));
						float n = Fbm(u * 3.4F + 8.0F, v * 3.4F + 8.0F, seed);
						float density = edge * (n * 1.8F - 0.15F);
						float alpha = SmoothStep(Clamp(Ramp(density, 0.0F, 0.3F), 0.0F, 1.0F)) * opacity;

						// Noisy brightness, darker towards the bottom left
						float n2 = Fbm(u * 5.5F + 3.0F, v * 5.5F + 3.0F, seed + 999U);
						float dark = Clamp(Ramp(v * 0.6F - u * 0.25F, -0.1F, 0.6F), 0.0F, 1.0F);
						float shade = (0.5F + 0.8F * n2) * (1.0F - 0.4F * dark * dark);
						shade = Clamp(shade * brightness, 0.0F, 1.0F);

						uint32_t a = static_cast<uint32_t>(alpha * 255.0F + 0.5F);
						uint32_t c = static_cast<uint32_t>(shade * 255.0F + 0.5F);
						pixels[x + y * size] = c | (c << 8) | (c << 16) | (a << 24);
					}
				}
			}

			void Load(IRenderer* r) {
				// The cached images belong to one renderer. Unload() resets lastRenderer when
				// the Client is destroyed, so a new renderer allocated at the same address is
				// never mistaken for the old one.
				if (r == lastRenderer)
					return;

				for (int i = 0; i < kSteadyVariants; i++) {
					Handle<Bitmap> bmp = Handle<Bitmap>::New(kSteadySize, kSteadySize);
					FillPuff(bmp->GetPixels(), kSteadySize, 1000U + static_cast<uint32_t>(i) * 7919U, kSteadyPuffRadius, 1.0F, 1.0F);
					steadyImages[i] = r->CreateImage(*bmp);
				}
				for (int i = 0; i < kExplosionFrames; i++) {
					Handle<Bitmap> bmp = Handle<Bitmap>::New(kExplosionSize, kExplosionSize);
					float t = static_cast<float>(i) / static_cast<float>(kExplosionFrames);
					float fadeIn = Mix(0.1F, 1.0F, Clamp(static_cast<float>(i) / 2.0F, 0.0F, 1.0F));
					float opacity = (1.0F - t) * fadeIn;
					float brightness = Mix(0.65F, 1.0F, t);
					FillPuff(bmp->GetPixels(), kExplosionSize, 77U, kExplosionPuffRadius, opacity, brightness);
					explosionImages[i] = r->CreateImage(*bmp);
				}

				lastRenderer = r;
			}

			int PickVariant() {
				static uint32_t counter = 0;
				return static_cast<int>(HashLattice(static_cast<int>(counter++), 0, 0x5EEDU) %
				                        static_cast<uint32_t>(kSteadyVariants));
			}
		} // namespace

		IImage& SmokeSpriteEntity::GetSequence(int i, IRenderer* r, Type type) {
			Load(r);
			if (type == Type::Steady) {
				SPAssert(i >= 0 && i < kSteadyVariants);
				return *steadyImages[i];
			} else {
				SPAssert(i >= 0 && i < kExplosionFrames);
				return *explosionImages[i];
			}
		}

		SmokeSpriteEntity::SmokeSpriteEntity(Client& client, Vector4 color, float fps, Type type)
		    : ParticleSpriteEntity(client, GetSequence(0, &client.GetRenderer(), type), color),
		      fps(fps),
		      type(type) {
			frame = 0.0F;
			variant = 0;
			if (type == Type::Steady) {
				variant = PickVariant();
				SetImage(GetSequence(variant, &GetRenderer(), type));
			}
		}

		void SmokeSpriteEntity::Preload(IRenderer* r) { Load(r); }

		void SmokeSpriteEntity::Unload() {
			for (auto& img : steadyImages)
				img = nullptr;
			for (auto& img : explosionImages)
				img = nullptr;
			lastRenderer = nullptr;
		}

		bool SmokeSpriteEntity::Update(float dt) {
			// Steady smoke keeps its variant; only explosions play through frames
			if (type == Type::Explosion) {
				frame += dt * fps;
				if (frame >= kExplosionSourceFrames)
					return false;

				int idx = static_cast<int>(frame * static_cast<float>(kExplosionFrames) /
										   kExplosionSourceFrames);
				if (idx > kExplosionFrames - 1)
					idx = kExplosionFrames - 1;
				SetImage(GetSequence(idx, &GetRenderer(), type));
			}

			return ParticleSpriteEntity::Update(dt);
		}
	} // namespace client
} // namespace spades