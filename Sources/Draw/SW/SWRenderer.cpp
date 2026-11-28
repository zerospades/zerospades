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

#include <algorithm>
#include <array>
#include <cfenv>
#include <cmath>
#include <cstdlib>

#include "SWFlatMapRenderer.h"
#include "SWImage.h"
#include "SWImageRenderer.h"
#include "SWMapRenderer.h"
#include "SWModel.h"
#include "SWModelRenderer.h"
#include "SWPort.h"
#include "SWRenderer.h"
#include <Client/GameMap.h>
#include <Core/Bitmap.h>
#include <Core/Settings.h>

#include "SWUtils.h"

DEFINE_SPADES_SETTING(r_swStatistics, "0");
DEFINE_SPADES_SETTING(r_swNumThreads, "4");

SPADES_SETTING(r_dlights);

namespace spades {
	namespace draw {
		namespace {
			// The depth of a pixel nothing has been drawn on: further than
			// anything a scene holds, so whatever is drawn there is nearer, and
			// fog, which goes by the depth, leaves it the fog's own colour.
			constexpr float kNothingDrawnDepth = 1.0e10F;
		} // namespace

		SWRenderer::SWRenderer(Handle<SWPort> _port, SWFeatureLevel level)
		    : featureLevel(level),
		      port(std::move(_port)),
		      map(nullptr),
		      fb(nullptr),
		      inited(false),
		      sceneUsedInThisFrame(false),
		      fogDistance(128.0F),
		      fogColor(MakeVector3(0, 0, 0)),
		      drawColorAlphaPremultiplied(MakeVector4(1, 1, 1, 1)),
		      legacyColorPremultiply(false),
		      lastTime(0),
		      duringSceneRendering(false) {

			SPADES_MARK_FUNCTION();

			SPAssert(port);

			SPLog("---- SWRenderer early initialization started ---");

#ifdef FE_DFL_DISABLE_SSE_DENORMS_ENV
			SPLog("initializing FPU");
			fesetenv(FE_DFL_DISABLE_SSE_DENORMS_ENV);
#endif

			SPLog("creating image manager");
			imageManager = std::make_shared<SWImageManager>();

			// Create the default white image right away
			SPLog("creating white image");
			whiteImage = imageManager->GetWhiteImage();

			SPLog("creating image renderer");
			imageRenderer = std::make_shared<SWImageRenderer>(featureLevel);
			imageRenderer->ResetPixelStatistics();
			renderStopwatch.Reset();

			SPLog("setting framebuffer.");
			SetFramebuffer(&port->GetFramebuffer());

			// alloc depth buffer
			SPLog("initializing depth buffer.");
			depthBuffer.resize(fb->GetWidth() * fb->GetHeight());
			imageRenderer->SetDepthBuffer(depthBuffer.data());

			SPLog("---- SWRenderer early initialization done ---");
		}

		SWRenderer::~SWRenderer() {
			SPADES_MARK_FUNCTION();

			Shutdown();
		}

		void SWRenderer::SetFramebuffer(spades::Bitmap* bmp) {
			if (bmp == nullptr)
				SPRaise("Framebuffer is null.");
			if (fb) {
				SPAssert(bmp->GetWidth() == fb->GetWidth());
				SPAssert(bmp->GetHeight() == fb->GetHeight());
			}
			fb = bmp;
			imageRenderer->SetFramebuffer(bmp);
			if ((bmp->GetWidth() & 7) || (bmp->GetHeight() & 7))
				SPRaise("Framebuffer size is not multiple of 8.");
		}

		void SWRenderer::Init() {
			SPADES_MARK_FUNCTION();

			SPLog("---- SWRenderer late initialization started ---");
			modelManager = std::make_shared<SWModelManager>();

			SPLog("creating model renderer");
			modelRenderer = std::make_shared<SWModelRenderer>(this, featureLevel);
			renderStopwatch.Reset();

			SPLog("---- SWRenderer late initialization done ---");

			inited = true;
		}

		void SWRenderer::Shutdown() {
			SPADES_MARK_FUNCTION();

			SetGameMap(nullptr);

			imageRenderer.reset();
			flatMapRenderer.reset();

			whiteImage = nullptr;
			imageManager.reset();
			modelManager.reset();
			map = nullptr;
			port = nullptr;

			inited = false;
		}

		Handle<client::IImage> SWRenderer::RegisterImage(const char* filename) {
			SPADES_MARK_FUNCTION();
			EnsureValid();
			return imageManager->RegisterImage(filename).Cast<client::IImage>();
		}

		Handle<client::IModel> SWRenderer::RegisterModel(const char* filename) {
			SPADES_MARK_FUNCTION();
			EnsureInitialized();
			return modelManager->RegisterModel(filename).Cast<client::IModel>();
		}

		void SWRenderer::ClearCache() {
			SPADES_MARK_FUNCTION();
			EnsureValid();
			imageManager->ClearCache();
			modelManager->ClearCache();
		}

		void SWRenderer::ReloadResources(const ResourceChanges& changes) {
			SPADES_MARK_FUNCTION();
			EnsureValid();
			imageManager->ReloadResources(changes);
			modelManager->ReloadResources(changes);
		}

		Handle<client::IImage> SWRenderer::CreateImage(spades::Bitmap& bmp) {
			SPADES_MARK_FUNCTION();
			EnsureValid();
			return imageManager->CreateImage(bmp).Cast<client::IImage>();
		}

		Handle<client::IModel> SWRenderer::CreateModel(spades::VoxelModel& model) {
			SPADES_MARK_FUNCTION();
			EnsureInitialized();
			return modelManager->CreateModel(model).Cast<client::IModel>();
		}

		void SWRenderer::SetGameMap(stmp::optional<client::GameMap&> map) {
			SPADES_MARK_FUNCTION();
			if (map)
				EnsureInitialized();
			if (map.get_pointer() == this->map.GetPointerOrNull())
				return;

			flatMapRenderer.reset();
			mapRenderer.reset();

			if (this->map)
				this->map->RemoveListener(this);
			this->map = map;
			if (this->map) {
				this->map->AddListener(this);
				flatMapRenderer = std::make_shared<SWFlatMapRenderer>(*this, map);
				mapRenderer = std::make_shared<SWMapRenderer>(*this, map.get_pointer(), featureLevel);
			}
		}

		void SWRenderer::SetFogColor(spades::Vector3 v) { fogColor = v; }

		void SWRenderer::BuildProjectionMatrix() {
			SPADES_MARK_FUNCTION();

			projectionMatrix = sceneDef.ToOpenGLProjectionMatrix();
			if (sceneDef.orthogonal) {
				// Everything drawn here takes its depth from the projected Z and
				// tests it as a distance along the view, which a frustum's is
				// near enough and a box's, running from -1 to 1, is not. Make it
				// that distance outright: the view looks down its own -Z.
				projectionMatrix.m[2] = 0.0F;
				projectionMatrix.m[6] = 0.0F;
				projectionMatrix.m[10] = -1.0F;
				projectionMatrix.m[14] = 0.0F;
			}
		}

		Vector2 SWRenderer::ViewHalfExtent() const {
			const float tanX = tanf(sceneDef.fovX * 0.5F);
			const float tanY = tanf(sceneDef.fovY * 0.5F);
			if (!sceneDef.orthogonal)
				return MakeVector2(tanX, tanY);
			const float halfHeight = sceneDef.orthoHeight * 0.5F;
			return MakeVector2(halfHeight * (tanX / tanY), halfHeight);
		}

		void SWRenderer::BuildView() {
			SPADES_MARK_FUNCTION();

			viewMatrix = sceneDef.ToViewMatrix();
		}

		void SWRenderer::BuildFrustrum() {
			// far/near
			frustrum[0] = Plane3::PlaneWithPointOnPlane(sceneDef.viewOrigin, sceneDef.viewAxis[2]);
			frustrum[1] = frustrum[0].Flipped();
			frustrum[0].w -= sceneDef.zNear;
			frustrum[1].w += sceneDef.zFar;

			if (sceneDef.orthogonal) {
				// A box, not a pyramid: the sides are parallel to the line of
				// sight and stand half the view's height and width out from it.
				const Vector2 half = ViewHalfExtent();
				const Vector3& side = sceneDef.viewAxis[0];
				const Vector3& up = sceneDef.viewAxis[1];
				frustrum[2] =
				  Plane3::PlaneWithPointOnPlane(sceneDef.viewOrigin - side * half.x, side);
				frustrum[3] =
				  Plane3::PlaneWithPointOnPlane(sceneDef.viewOrigin + side * half.x, -side);
				frustrum[4] = Plane3::PlaneWithPointOnPlane(sceneDef.viewOrigin - up * half.y, up);
				frustrum[5] =
				  Plane3::PlaneWithPointOnPlane(sceneDef.viewOrigin + up * half.y, -up);
				return;
			}

			float xCos = cosf(sceneDef.fovX * 0.5F);
			float xSin = sinf(sceneDef.fovX * 0.5F);
			float yCos = cosf(sceneDef.fovY * 0.5F);
			float ySin = sinf(sceneDef.fovY * 0.5F);

			frustrum[2] = Plane3::PlaneWithPointOnPlane(
			  sceneDef.viewOrigin, sceneDef.viewAxis[2] * xSin - sceneDef.viewAxis[0] * xCos);
			frustrum[3] = Plane3::PlaneWithPointOnPlane(
			  sceneDef.viewOrigin, sceneDef.viewAxis[2] * xSin + sceneDef.viewAxis[0] * xCos);
			frustrum[4] = Plane3::PlaneWithPointOnPlane(
			  sceneDef.viewOrigin, sceneDef.viewAxis[2] * ySin - sceneDef.viewAxis[1] * yCos);
			frustrum[5] = Plane3::PlaneWithPointOnPlane(
			  sceneDef.viewOrigin, sceneDef.viewAxis[2] * ySin + sceneDef.viewAxis[1] * yCos);
		}

		template <SWFeatureLevel> void SWRenderer::ApplyDynamicLight(const DynamicLight& light) {
			int fw = this->fb->GetWidth();
			int fh = this->fb->GetHeight();

			// Across the view per unit of depth in a perspective view, and
			// outright in a parallel one, where nothing spreads with distance.
			const Vector2 half = ViewHalfExtent();
			const bool spreads = !sceneDef.orthogonal;
			float fovX = half.x;
			float fovY = half.y;

			float dvx = -fovX * 2.0F / static_cast<float>(fw);
			float dvy = -fovY * 2.0F / static_cast<float>(fh);

			int minX = light.minX;
			int minY = light.minY;
			int maxX = light.maxX;
			int maxY = light.maxY;
			int lightHeight = maxY - minY;

			SPAssert(minX >= 0);
			SPAssert(minY >= 0);
			SPAssert(maxX <= fw);
			SPAssert(maxY <= fh);

			Vector3 lightCenter;
			Vector3 diff = light.param.origin - sceneDef.viewOrigin;
			lightCenter.x = Vector3::Dot(diff, sceneDef.viewAxis[0]);
			lightCenter.y = Vector3::Dot(diff, sceneDef.viewAxis[1]);
			lightCenter.z = Vector3::Dot(diff, sceneDef.viewAxis[2]);

			int lightR = ToFixedFactor8(light.param.color.x);
			int lightG = ToFixedFactor8(light.param.color.y);
			int lightB = ToFixedFactor8(light.param.color.z);

			// Dynamic lights are not dimmed: they light the world's own colours, which
			// the frame no longer holds once the daylight has dimmed it.
			const uint32_t* albedoPixels =
			  albedoBuffer.empty() ? this->fb->GetPixels() : albedoBuffer.data();

			float invRadius2 = 1.0F / (light.param.radius * light.param.radius);

			InvokeParallel2([=](unsigned int threadId, unsigned int numThreads) {
				int startY = lightHeight * threadId / numThreads;
				int endY = lightHeight * (threadId + 1) / numThreads;
				startY += minY;
				endY += minY;

				auto* fb = this->fb->GetPixels();
				float* db = depthBuffer.data();
				const uint32_t* albedo = albedoPixels;
				fb += startY * fw + minX;
				db += startY * fw + minX;
				albedo += startY * fw + minX;

				float vy = fovY + dvy * startY;
				float vx = fovX + dvx * minX;

				int lightWidth = maxX - minX;

				for (int y = startY; y < endY; y++) {
					float vx2 = vx;
					auto* fb2 = fb;
					auto* db2 = db;
					const uint32_t* albedo2 = albedo;

					for (int x = lightWidth; x > 0; x--) {
						Vector3 pos;

						pos.z = *db2;
						pos.x = spreads ? vx2 * pos.z : vx2;
						pos.y = spreads ? vy * pos.z : vy;

						pos -= lightCenter;

						float dist = pos.GetSquaredLength();
						dist *= invRadius2;

						if (dist < 1.0F) {
							float strength = 1.0F - dist;
							strength *= strength;
							strength *= 256.0F;

							int factor = static_cast<int>(strength);

							int actualLightR = lightR * factor;
							int actualLightG = lightG * factor;
							int actualLightB = lightB * factor;

							auto srcColor = *fb2;
							auto srcColorR = (srcColor >> 16) & 0xFF;
							auto srcColorG = (srcColor >> 8) & 0xFF;
							auto srcColorB = srcColor & 0xFF;

							auto albedoColor = *albedo2;
							actualLightR *= (albedoColor >> 16) & 0xFF;
							actualLightG *= (albedoColor >> 8) & 0xFF;
							actualLightB *= albedoColor & 0xFF;

							auto destColorR = actualLightR >> 16;
							auto destColorG = actualLightG >> 16;
							auto destColorB = actualLightB >> 16;

							destColorR = std::min<uint32_t>(destColorR + srcColorR, 255);
							destColorG = std::min<uint32_t>(destColorG + srcColorG, 255);
							destColorB = std::min<uint32_t>(destColorB + srcColorB, 255);

							uint32_t destColor =
							  destColorB | (destColorG << 8) | (destColorR << 16);

							*fb2 = destColor;
						}

						vx2 += dvx;
						fb2++;
						db2++;
						albedo2++;
					}

					vy += dvy;
					fb += fw;
					db += fw;
					albedo += fw;
				}
			});
		}

		void SWRenderer::ApplyDaylight() {
			const int factor = ToFixedFactor8(sceneDef.daylight);
			if (factor >= 256) {
				albedoBuffer.clear();
				return;
			}

			const int fw = this->fb->GetWidth();
			const int fh = this->fb->GetHeight();
			const uint32_t factor32 = static_cast<uint32_t>(factor);

			const uint32_t* pixels = this->fb->GetPixels();
			albedoBuffer.assign(pixels, pixels + fw * fh);

			InvokeParallel2([&](unsigned int threadId, unsigned int numThreads) {
				auto* px = this->fb->GetPixels() + fw * (fh * threadId / numThreads);
				auto* end = this->fb->GetPixels() + fw * (fh * (threadId + 1) / numThreads);
				for (; px != end; px++) {
					uint32_t color = *px;
					uint32_t v1 = ((color & 0xFF00FF) * factor32) & 0xFF00FF00;
					uint32_t v2 = ((color & 0xFF00) * factor32) & 0xFF0000;
					*px = (v1 | v2) >> 8;
				}
			});
		}

		template <SWFeatureLevel level> void SWRenderer::ApplyFog() {
			int fw = this->fb->GetWidth();
			int fh = this->fb->GetHeight();

			float fovX = tanf(sceneDef.fovX * 0.5F);
			float fovY = tanf(sceneDef.fovY * 0.5F);

			float dvx = -fovX * 2.0F / static_cast<float>(fw / 4);
			float dvy = -fovY * 2.0F / static_cast<float>(fh / 4);

			Vector3 fogColor = GetFogColor();
			int fogR = ToFixed8(fogColor.x);
			int fogG = ToFixed8(fogColor.y);
			int fogB = ToFixed8(fogColor.z);
			uint32_t fog1 = static_cast<uint32_t>(fogB + fogR * 0x10000);
			uint32_t fog2 = static_cast<uint32_t>(fogG * 0x100);

			float scale = 255.0F / fogDistance;

			InvokeParallel2([&](unsigned int threadId, unsigned int numThreads) {
				int startY = fh * threadId / numThreads;
				int endY = fh * (threadId + 1) / numThreads;
				startY &= ~3;
				endY &= ~3;

				float vy = fovY;
				auto* fb = this->fb->GetPixels();
				float* db = depthBuffer.data();

				vy += dvy * (startY >> 2);
				fb += fw * startY;
				db += fw * startY;

				for (int y = startY; y < endY; y += 4) {
					float vx = fovX;

					for (int x = 0; x < fw; x += 4) {
						// The distance from the eye, which the depth along the view
						// is short of off the view's middle; in a parallel
						// projection there is no eye, and the depth is the distance.
						float depthScale = scale;
						if (!sceneDef.orthogonal) {
							depthScale = (1.0F + vx * vx + vy * vy);
							depthScale *= fastRSqrt(depthScale) * scale;
						}
						auto* fb2 = fb + x;
						auto* db2 = db + x;
						for (int by = 0; by < 4; by++) {
							auto* fb3 = fb2;
							auto* db3 = db2;

							for (int bx = 0; bx < 4; bx++) {
								float dist = *db3 * depthScale;
								int factor = std::min(static_cast<int>(dist), 256);
								factor = std::max(0, factor);
								int factor2 = 256 - factor;

								uint32_t color = *fb3;
								uint32_t v1 = (color & 0xFF00FF) * factor2;
								uint32_t v2 = (color & 0xFF00) * factor2;
								v1 += fog1 * factor;
								v2 += fog2 * factor;
								v1 &= 0xFF00FF00;
								v2 &= 0xFF0000;
								*fb3 = (v1 | v2) >> 8;

								fb3++;
								db3++;
							}

							fb2 += fw;
							db2 += fw;
						}

						vx += dvx;
					}

					vy += dvy;
					fb += fw * 4;
					db += fw * 4;
				}
			});

		} // ApplyFog()

#if ENABLE_SSE2

		template <> void SWRenderer::ApplyFog<SWFeatureLevel::SSE2>() {
			int fw = this->fb->GetWidth();
			int fh = this->fb->GetHeight();

			float fovX = tanf(sceneDef.fovX * 0.5F);
			float fovY = tanf(sceneDef.fovY * 0.5F);

			float dvx = -fovX * 2.0F / static_cast<float>(fw / 4);
			float dvy = -fovY * 2.0F / static_cast<float>(fh / 4);

			Vector3 fogColor = GetFogColor();
			int fogR = ToFixed8(fogColor.x);
			int fogG = ToFixed8(fogColor.y);
			int fogB = ToFixed8(fogColor.z);
			__m128i fog = _mm_setr_epi16(fogB, fogG, fogR, 0, fogB, fogG, fogR, 0);

			float scale = 255.0F / fogDistance;

			InvokeParallel2([&](unsigned int threadId, unsigned int numThreads) {
				int startY = fh * threadId / numThreads;
				int endY = fh * (threadId + 1) / numThreads;
				startY &= ~3;
				endY &= ~3;

				float vy = fovY;
				auto* fb = this->fb->GetPixels();
				float* db = depthBuffer.data();

				vy += dvy * (startY >> 2);
				fb += fw * startY;
				db += fw * startY;

				for (int y = startY; y < endY; y += 4) {
					float vx = fovX;

					for (int x = 0; x < fw; x += 4) {
						// The distance from the eye, which the depth along the view
						// is short of off the view's middle; in a parallel
						// projection there is no eye, and the depth is the distance.
						float depthScale = scale;
						if (!sceneDef.orthogonal) {
							depthScale = (1.0F + vx * vx + vy * vy);
							depthScale *= fastRSqrt(depthScale) * scale;
						}
						auto depthScale4 = _mm_set1_ps(depthScale);

						auto* fb2 = fb + x;
						auto* db2 = db + x;
						for (int by = 0; by < 4; by++) {
							auto* fb3 = fb2;
							auto* db3 = db2;

							auto dist = _mm_load_ps(db3);
							auto color = _mm_load_si128(reinterpret_cast<__m128i*>(fb3));

							dist = _mm_mul_ps(dist, depthScale4);
							dist = _mm_max_ps(dist, _mm_set1_ps(0.0F));
							dist = _mm_min_ps(dist, _mm_set1_ps(256.0F));
							auto factorX = _mm_cvtps_epi32(dist);
							auto factorY = _mm_sub_epi32(_mm_set1_epi32(0x100), factorX);

							factorX = _mm_shufflelo_epi16(factorX, 0xa0);
							factorX = _mm_shufflehi_epi16(factorX, 0xa0);
							factorY = _mm_shufflelo_epi16(factorY, 0xa0);
							factorY = _mm_shufflehi_epi16(factorY, 0xa0);

							// first 2px
							auto color1 = _mm_unpacklo_epi8(color, _mm_setzero_si128());
							auto factor1X = _mm_shuffle_epi32(factorY, 0x50);
							auto factor1Y = _mm_shuffle_epi32(factorX, 0x50);
							color1 = _mm_mullo_epi16(color1, factor1X);
							auto fog1 = _mm_mullo_epi16(fog, factor1Y);
							fog1 = _mm_adds_epu16(fog1, color1);
							fog1 = _mm_srli_epi16(fog1, 8);

							// next 2px
							auto color2 = _mm_unpackhi_epi8(color, _mm_setzero_si128());
							auto factor2X = _mm_shuffle_epi32(factorY, 0xfa);
							auto factor2Y = _mm_shuffle_epi32(factorX, 0xfa);
							color2 = _mm_mullo_epi16(color2, factor2X);
							auto fog2 = _mm_mullo_epi16(fog, factor2Y);
							fog2 = _mm_adds_epu16(fog2, color2);
							fog2 = _mm_srli_epi16(fog2, 8);

							auto pack = _mm_packus_epi16(fog1, fog2);
							_mm_store_si128(reinterpret_cast<__m128i*>(fb3), pack);

							fb2 += fw;
							db2 += fw;
						}

						vx += dvx;
					}

					vy += dvy;
					fb += fw * 4;
					db += fw * 4;
				}
			});

		} // ApplyFog()

#endif

		void SWRenderer::EnsureSceneStarted() {
			SPADES_MARK_FUNCTION_DEBUG();
			if (!duringSceneRendering)
				SPRaise("Illegal call outside of StartScene ... EndScene");
		}

		void SWRenderer::EnsureSceneNotStarted() {
			SPADES_MARK_FUNCTION_DEBUG();
			if (duringSceneRendering)
				SPRaise("Illegal call between StartScene ... EndScene");
		}

		void SWRenderer::EnsureInitialized() {
			SPADES_MARK_FUNCTION_DEBUG();
			if (!inited)
				SPRaise("Renderer is not initialized");
			EnsureValid();
		}

		void SWRenderer::EnsureValid() {
			SPADES_MARK_FUNCTION_DEBUG();
			if (!port)
				SPRaise("Renderer is not valid");
		}

		void SWRenderer::StartScene(const client::SceneDefinition& def) {
			SPADES_MARK_FUNCTION();

			EnsureInitialized();
			EnsureSceneNotStarted();

			sceneDef = def;
			duringSceneRendering = true;

			BuildProjectionMatrix();
			BuildView();
			BuildFrustrum();

			projectionViewMatrix = projectionMatrix * viewMatrix;
		}

		void SWRenderer::RenderModel(client::IModel& model, const client::ModelRenderParam& param) {
			SPADES_MARK_FUNCTION();
			EnsureInitialized();
			EnsureSceneStarted();

			SWModel& swModel = dynamic_cast<SWModel&>(model);

			Model m;
			m.model = swModel;
			m.param = param;

			models.push_back(m);
		}

		void SWRenderer::AddLight(const client::DynamicLightParam& param) {
			SPADES_MARK_FUNCTION();
			if (!r_dlights && !param.alwaysLit)
				return;

			EnsureInitialized();
			EnsureSceneStarted();

			if (param.type != client::DynamicLightTypePoint)
				return; // TODO: support non-point lights

			Vector3 diff = param.origin - sceneDef.viewOrigin;
			float rad2 = param.radius * param.radius;
			float sqrLength = diff.GetSquaredLength();

			float fogCullRange = param.radius + fogDistance;
			if (sqrLength > fogCullRange * fogCullRange) {
				// fog cull
				return;
			}

			DynamicLight light;
			if (sqrLength < rad2) {
				light.minX = 0;
				light.minY = 0;
				light.maxX = fb->GetWidth();
				light.maxY = fb->GetHeight();
			} else if (sceneDef.orthogonal) {
				// The bounds below are a cone's from the eye, which a parallel
				// view has none of: the whole screen, tested pixel by pixel.
				light.minX = 0;
				light.minY = 0;
				light.maxX = fb->GetWidth();
				light.maxY = fb->GetHeight();
			} else if (Vector3::Dot(diff, sceneDef.viewAxis[2]) < 0.0F) {
				// view plane cull
				return;
			} else {
				auto viewRange = [](float cx, float cy, float fov,
				                    float screenSize) -> std::array<int, 2> {
					auto trans = [screenSize, fov](float v) {
						v = (v / fov) * 0.5F + 0.5F;
						v = std::max(v, 0.0F);
						v = std::min(v, 1.0F);
						v *= screenSize;
						return static_cast<int>(v);
					};
					auto dist = cx * cx + cy * cy - 1.0F;
					if (dist <= 0.0F)
						return std::array<int, 2>{{0, static_cast<int>(screenSize)}};

					auto denom = cx * cx - 1.0F;
					if (fabsf(denom) < 1.0E-10F)
						denom = 1.0E-8F;
					denom = 1.0F / denom;

					dist = sqrtf(dist);

					if (cx <= 1.0F) {
						if (cy > 0.0F) {
							return std::array<int, 2>{{trans(cx * cy - dist), static_cast<int>(screenSize)}};
						} else {
							return std::array<int, 2>{{0, trans(cx * cy + dist)}};
						}
					} else {
						return std::array<int, 2>{{trans(cx * cy - dist), trans(cx * cy + dist)}};
					}
				};
				auto invRad = 1.0F / param.radius;
				auto rangeX = viewRange(Vector3::Dot(diff, sceneDef.viewAxis[2]) * invRad,
				                        Vector3::Dot(diff, sceneDef.viewAxis[0]) * invRad,
				                        tanf(sceneDef.fovX * 0.5F), ScreenWidth());
				auto rangeY = viewRange(Vector3::Dot(diff, sceneDef.viewAxis[1]) * invRad,
				                        Vector3::Dot(diff, sceneDef.viewAxis[0]) * invRad,
				                        tanf(sceneDef.fovY * 0.5F), ScreenHeight());
				light.minX = rangeX[0];
				light.maxX = rangeX[1];
				light.minY = rangeY[0];
				light.maxY = rangeY[1];
			}

			light.param = param;
			lights.push_back(light);
		}

		void SWRenderer::AddDebugLine(spades::Vector3 a, spades::Vector3 b, spades::Vector4 color) {
			EnsureInitialized();
			EnsureSceneStarted();

			DebugLine l = {a, b, color};
			debugLines.push_back(l);
		}

		void SWRenderer::AddSprite(client::IImage& image, spades::Vector3 center, float radius,
		                           float rotation) {
			SPADES_MARK_FUNCTION();
			EnsureInitialized();
			EnsureSceneStarted();

			if (!SphereFrustrumCull(center, radius * 1.5f))
				return;

			SWImage& swImage = dynamic_cast<SWImage&>(image);

			sprites.push_back(Sprite());
			auto& spr = sprites.back();

			spr.img = swImage;
			spr.center = center;
			spr.radius = radius;
			spr.rotation = rotation;
			spr.color = drawColorAlphaPremultiplied;

			// A scattering sprite reflects the world's light, which the daylight dims;
			// an emissive one keeps its own.
			Vector4& c = spr.color;
			if (!(c.x > c.w || c.y > c.w || c.z > c.w)) {
				c.x *= sceneDef.daylight;
				c.y *= sceneDef.daylight;
				c.z *= sceneDef.daylight;
			}
		}

		void SWRenderer::AddLongSprite(client::IImage&, spades::Vector3 p1, spades::Vector3 p2,
		                               float radius) {
			SPADES_MARK_FUNCTION();
			EnsureInitialized();
			EnsureSceneStarted();
			// TODO: long sprite
		}

		void SWRenderer::AddGlare(client::IImage& image, const client::GlareParam& param) {
			SPADES_MARK_FUNCTION();
			EnsureInitialized();
			EnsureSceneStarted();

			Glare glare;
			glare.img = dynamic_cast<SWImage&>(image);
			glare.param = param;
			glares.push_back(std::move(glare));
		}

		float SWRenderer::GetGlareVisibility(const Vector4& clip) {
			const int fw = fb->GetWidth();
			const int fh = fb->GetHeight();

			// The depth buffer holds the distance along the view axis, as `clip.w` is.
			const float sourceDepth = clip.w - client::GlareParam::SourceOcclusionMargin;

			// Where the light is on the frame, and how far around that its lens
			// reaches, at least a pixel
			const float centreX = (clip.x / clip.w * 0.5F + 0.5F) * fw;
			const float centreY = (0.5F - clip.y / clip.w * 0.5F) * fh;
			const float spreadX = std::max(client::GlareParam::SourceRadius /
			                                 (clip.w * std::tan(sceneDef.fovX * 0.5F)) * 0.5F * fw,
			                               1.0F);
			const float spreadY = std::max(client::GlareParam::SourceRadius /
			                                 (clip.w * std::tan(sceneDef.fovY * 0.5F)) * 0.5F * fh,
			                               1.0F);

			// Over a 3x3 grid across its lens: anything the scene drew in front of it,
			// a player as much as a wall, hides it, and one half in front of it hides
			// half its glare.
			int seen = 0;
			for (int y = -1; y <= 1; y++) {
				for (int x = -1; x <= 1; x++) {
					const int px = static_cast<int>(std::floor(centreX + x * spreadX));
					const int py = static_cast<int>(std::floor(centreY + y * spreadY));

					// Off the frame, nothing is known to be in front of it.
					if (px < 0 || py < 0 || px >= fw || py >= fh ||
					    depthBuffer[px + py * fw] >= sourceDepth)
						seen++;
				}
			}
			return seen * (1.0F / 9.0F);
		}

		void SWRenderer::DrawGlares() {
			if (glares.empty())
				return;

			// Drawn as 2D images in their own colours, leaving the caller's alone
			const Vector4 savedColor = drawColorAlphaPremultiplied;
			const bool savedLegacyColorPremultiply = legacyColorPremultiply;

			const float sw = ScreenWidth();
			const float sh = ScreenHeight();

			for (const Glare& glare : glares) {
				const client::GlareParam& param = glare.param;

				// `w` is how far ahead of the camera the light is.
				const Vector4 clip = projectionViewMatrix * param.origin;
				if (clip.w <= sceneDef.zNear)
					continue;

				const float visibility = GetGlareVisibility(clip);
				if (visibility <= 0.0F)
					continue;

				const float x = (clip.x / clip.w * 0.5F + 0.5F) * sw;
				const float y = (0.5F - clip.y / clip.w * 0.5F) * sh;
				const Vector3 color = param.color * visibility;

				// Added onto the frame: a zero alpha keeps what is underneath.
				SetColorAlphaPremultiplied(MakeVector4(color.x, color.y, color.z, 0.0F));
				DrawImage(*glare.img, AABB2(x - param.radius, y - param.radius,
				                            param.radius * 2.0F, param.radius * 2.0F));
			}

			drawColorAlphaPremultiplied = savedColor;
			legacyColorPremultiply = savedLegacyColorPremultiply;
			glares.clear();
		}

		void SWRenderer::AddImagePlane(client::IImage& image, Vector3 origin, Vector3 axisU,
		                               Vector3 axisV) {
			SPADES_MARK_FUNCTION();
			EnsureInitialized();
			EnsureSceneStarted();

			planes.push_back(Plane());
			auto& plane = planes.back();
			plane.img = dynamic_cast<SWImage&>(image);
			plane.origin = origin;
			plane.axisU = axisU;
			plane.axisV = axisV;
			plane.color = drawColorAlphaPremultiplied;
		}

		static uint32_t ConvertColor32(Vector4 col) {
			auto convertColor = [](float f) {
				int i = static_cast<int>(f * 255.0F + 0.5F);
				return static_cast<uint32_t>(Clamp(i, 0, 255));
			};
			uint32_t c;
			c = convertColor(col.x);
			c |= convertColor(col.y) << 8;
			c |= convertColor(col.z) << 16;
			c |= convertColor(col.w) << 24;
			return c;
		}

		Handle<Bitmap> SWRenderer::EndSceneToBitmap() {
			// The scene is rasterized straight into the frame, over whatever it
			// held, so the frame is the picture.
			EndScene();
			return ReadBitmap();
		}

		void SWRenderer::EndScene() {
			EnsureInitialized();
			EnsureSceneStarted();

			// clear scene; the sky is dimmed with the world below
			auto* px = this->fb->GetPixels();
			std::fill(px, px + fb->GetWidth() * fb->GetHeight(),
				ConvertColor32(MakeVector4(fogColor.x, fogColor.y, fogColor.z, 1.0F)));

			// The map, which fills the depth buffer; where there is none to draw --
			// a scene of models alone, as the model editor's -- nothing is nearer
			// than anything yet.
			if (!sceneDef.skipWorld && mapRenderer) {
				// flat map renderer sends 'Update RLE' to map renderer.
				// rendering map before this leads to the corrupted renderer image.
				flatMapRenderer->Update();
				mapRenderer->Render(sceneDef, *fb, depthBuffer.data());
			} else {
				std::fill(depthBuffer.begin(), depthBuffer.end(), kNothingDrawnDepth);
			}

			{
				// draw models
				for (const auto& m : models)
					modelRenderer->Render(*m.model, m.param);
				models.clear();

				ApplyDaylight();

				// deferred lighting
				for (const auto& light : lights)
					ApplyDynamicLight<SWFeatureLevel::None>(light);
				lights.clear();

#if ENABLE_SSE2
				if (static_cast<int>(featureLevel) >= static_cast<int>(SWFeatureLevel::SSE2))
					ApplyFog<SWFeatureLevel::SSE2>();
				else
#endif
					ApplyFog<SWFeatureLevel::None>();

				// render sprites
				{
					imageRenderer->SetShaderType(SWImageRenderer::ShaderType::Sprite);
					imageRenderer->SetMatrix(projectionViewMatrix);
					imageRenderer->SetZRange(sceneDef.zNear, sceneDef.zFar);

					auto right = sceneDef.viewAxis[0];
					auto up = sceneDef.viewAxis[1];
					for (std::size_t i = 0; i < sprites.size(); i++) {
						auto& spr = sprites[i];
						float s = sinf(spr.rotation) * (spr.radius * 0.5F);
						float c = cosf(spr.rotation) * (spr.radius * 0.5F);
						auto trans = [s, c, &spr, right, up](float x, float y) {
							auto v = spr.center;
							v += right * (c * x - s * y);
							v += up * (s * x + c * y);
							return MakeVector4(v.x, v.y, v.z, 1.0F);
						};

						auto x1 = trans(-1, -1);
						auto x2 = trans(1, -1);
						auto x3 = trans(-1, 1);
						auto x4 = trans(1, 1);

						// The UV range of the image itself, excluding the power-of-two padding
						const Vector2 uvMax = spr.img->GetUVScale();

						SWImageRenderer::Vertex v1, v2, v3;
						v1.color = v2.color = v3.color = spr.color;
						v1.uv = MakeVector2(0, 0);
						v1.position = x1;
						v2.uv = MakeVector2(uvMax.x, 0);
						v2.position = x2;
						v3.uv = MakeVector2(0, uvMax.y);
						v3.position = x3;
						imageRenderer->DrawPolygon(spr.img.GetPointerOrNull(), v1, v2, v3);
						v1.uv = MakeVector2(uvMax.x, 0);
						v1.position = x2;
						v2.uv = MakeVector2(uvMax.x, uvMax.y);
						v2.position = x4;
						v3.uv = MakeVector2(0, uvMax.y);
						v3.position = x3;
						imageRenderer->DrawPolygon(spr.img.GetPointerOrNull(), v1, v2, v3);
					}
					sprites.clear();

					// Image planes take the sprites' way: corners in the world,
					// depth tested against what was drawn.
					for (const auto& plane : planes) {
						auto at = [&](float u, float v) {
							const Vector3 p = plane.origin + plane.axisU * u + plane.axisV * v;
							return MakeVector4(p.x, p.y, p.z, 1.0F);
						};
						const Vector2 uvMax = plane.img->GetUVScale();
						SWImageRenderer::Vertex v1, v2, v3;
						v1.color = v2.color = v3.color = plane.color;
						v1.uv = MakeVector2(0, 0);
						v1.position = at(0, 0);
						v2.uv = MakeVector2(uvMax.x, 0);
						v2.position = at(1, 0);
						v3.uv = MakeVector2(0, uvMax.y);
						v3.position = at(0, 1);
						imageRenderer->DrawPolygon(plane.img.GetPointerOrNull(), v1, v2, v3);
						v1.uv = MakeVector2(uvMax.x, 0);
						v1.position = at(1, 0);
						v2.uv = MakeVector2(uvMax.x, uvMax.y);
						v2.position = at(1, 1);
						v3.uv = MakeVector2(0, uvMax.y);
						v3.position = at(0, 1);
						imageRenderer->DrawPolygon(plane.img.GetPointerOrNull(), v1, v2, v3);
					}
				}
			}
			// Kept for one scene only, whether or not it drew the world.
			planes.clear();

			// render debug lines
			{
				float cw = fb->GetWidth() * 0.5F;
				float ch = fb->GetHeight() * 0.5F;
				for (size_t i = 0; i < debugLines.size(); i++) {
					auto& l = debugLines[i];

					// SWRenderer's depth value is based on view Z coord
					Vector3 a = l.v1, b = l.v2;
					float d1 = Vector3::Dot(a - sceneDef.viewOrigin, sceneDef.viewAxis[2]);
					float d2 = Vector3::Dot(b - sceneDef.viewOrigin, sceneDef.viewAxis[2]);

					// A line reaching behind the view is cut where it comes into it,
					// not left out: the ground grid of an editor is made of lines
					// far longer than the view is deep.
					const float nearest = std::max(sceneDef.zNear, 0.001F);
					if (d1 < nearest && d2 < nearest)
						continue;
					if (d1 < nearest) {
						a += (b - a) * ((nearest - d1) / (d2 - d1));
						d1 = nearest;
					} else if (d2 < nearest) {
						b += (a - b) * ((nearest - d2) / (d1 - d2));
						d2 = nearest;
					}

					auto v1 = projectionViewMatrix * a;
					auto v2 = projectionViewMatrix * b;
					d1 = fastRcp(d1);
					d2 = fastRcp(d2);

					v1 *= fastRcp(v1.w);
					v2 *= fastRcp(v2.w);

					int x1 = static_cast<int>(v1.x * cw + cw);
					int y1 = static_cast<int>(ch - v1.y * ch);
					int x2 = static_cast<int>(v2.x * cw + cw);
					int y2 = static_cast<int>(ch - v2.y * ch);

					auto* fb = this->fb->GetPixels();
					auto* db = this->depthBuffer.data();
					int fw = this->fb->GetWidth();
					int fh = this->fb->GetHeight();

					uint32_t col = ToFixed8(l.color.z)
								| (ToFixed8(l.color.y) << 8)
								| (ToFixed8(l.color.x) << 16);

					if (x1 == x2 && y1 == y2) {
						if (x1 >= 0 && y1 >= 0 && x1 < fw && y1 < fh) {
							d1 = fastRcp(d1);
							if (d1 < db[x1 + y1 * fw])
								fb[x1 + y1 * fw] = col;
						}
						continue;
					}

					if (abs(x2 - x1) > abs(y2 - y1)) {
						if (x1 >= x2) {
							std::swap(x1, x2);
							std::swap(y1, y2);
							std::swap(d1, d2);
						}
						int sgn = (y2 > y1) ? 1 : -1;
						int cy = y1;
						int dy = abs(y2 - y1);
						int fract = 0;
						int divisor = x2 - x1;
						int minX = std::max(x1, 0);
						int maxX = std::min(x2, fw - 1);
						float depth = d1, ddepth = (d2 - d1) * fastRcp(x2 - x1 + 1.0F);
						if (x1 < 0) {
							long long v = dy;
							v *= -x1;
							cy += sgn * ((int)v / divisor);
							fract = v % divisor;
							depth -= x1 * ddepth;
						}
						fb += minX;
						db += minX;
						for (int x = minX; x <= maxX; x++) {
							if (cy >= 0 && cy < fh) {
								float d = fastRcp(depth);
								// skip depth check if world rendering is skipped
								if (d < db[fw * cy])
									fb[fw * cy] = col;
							}
							fract += dy;
							if (fract >= divisor) {
								cy += sgn;
								fract -= divisor;
							}
							depth += ddepth;
							fb++;
							db++;
						}
					} else {
						if (y1 >= y2) {
							std::swap(x1, x2);
							std::swap(y1, y2);
							std::swap(d1, d2);
						}
						int sgn = (x2 > x1) ? 1 : -1;
						int cx = x1;
						int dx = abs(x2 - x1);
						int fract = 0;
						int divisor = y2 - y1;
						int minY = std::max(y1, 0);
						int maxY = std::min(y2, fh - 1);
						float depth = d1, ddepth = (d2 - d1) * fastRcp(y2 - y1 + 1.0F);
						if (y1 < 0) {
							long long v = dx;
							v *= -y1;
							cx += sgn * ((int)v / divisor);
							fract = v % divisor;
							depth -= x1 * ddepth;
						}
						fb += minY * fw;
						db += minY * fw;
						for (int y = minY; y <= maxY; y++) {
							if (cx >= 0 && cx < fw) {
								float d = fastRcp(depth);
								// skip depth check if world rendering is skipped
								if (d < db[cx])
									fb[cx] = col;
							}
							fract += dx;
							if (fract >= divisor) {
								cx += sgn;
								fract -= divisor;
							}
							depth += ddepth;
							fb += fw;
							db += fw;
						}
					}
				}
				debugLines.clear();
			}

			// all objects were rendered

			duringSceneRendering = false;

			// The glares go onto the finished frame like the 2D drawing that follows.
			DrawGlares();
		}

		void SWRenderer::MultiplyScreenColor(spades::Vector3 v) { EnsureSceneNotStarted(); }

		void SWRenderer::SetColor(spades::Vector4 col) {
			EnsureValid();
			drawColorAlphaPremultiplied = col;
			legacyColorPremultiply = true;
		}

		void SWRenderer::SetColorAlphaPremultiplied(spades::Vector4 col) {
			EnsureValid();
			legacyColorPremultiply = false;
			drawColorAlphaPremultiplied = col;
		}

		void SWRenderer::DrawImage(stmp::optional<client::IImage&> image,
		                           const spades::Vector2& outTopLeft) {
			SPADES_MARK_FUNCTION();

			if (image == nullptr)
				SPRaise("Size must be specified when null image is provided");

			DrawImage(image,
			          AABB2(outTopLeft.x, outTopLeft.y, image->GetWidth(), image->GetHeight()),
			          AABB2(0, 0, image->GetWidth(), image->GetHeight()));
		}

		void SWRenderer::DrawImage(stmp::optional<client::IImage&> image,
		                           const spades::AABB2& outRect) {
			SPADES_MARK_FUNCTION();

			DrawImage(image, outRect,
			          AABB2(0, 0, image ? image->GetWidth() : 0, image ? image->GetHeight() : 0));
		}

		void SWRenderer::DrawImage(stmp::optional<client::IImage&> image,
		                           const spades::Vector2& outTopLeft, const spades::AABB2& inRect) {
			SPADES_MARK_FUNCTION();

			DrawImage(image,
			          AABB2(outTopLeft.x, outTopLeft.y, inRect.GetWidth(), inRect.GetHeight()),
			          inRect);
		}

		void SWRenderer::DrawImage(stmp::optional<client::IImage&> image,
		                           const spades::AABB2& outRect, const spades::AABB2& inRect) {
			SPADES_MARK_FUNCTION();

			DrawImage(image, Vector2::Make(outRect.GetMinX(), outRect.GetMinY()),
			          Vector2::Make(outRect.GetMaxX(), outRect.GetMinY()),
			          Vector2::Make(outRect.GetMinX(), outRect.GetMaxY()), inRect);
		}

		void SWRenderer::DrawImage(stmp::optional<client::IImage&> image,
		                           const spades::Vector2& outTopLeft,
		                           const spades::Vector2& outTopRight,
		                           const spades::Vector2& outBottomLeft,
		                           const spades::AABB2& inRect) {
			SPADES_MARK_FUNCTION();

			EnsureValid();
			EnsureSceneNotStarted();

			// d = a + (b - a) + (c - a)
			//   = b + c - a
			Vector2 outBottomRight = outTopRight + outBottomLeft - outTopLeft;

			SWImage* img = dynamic_cast<SWImage*>(image.get_pointer());
			if (!img) {
				if (!image) {
					// Use white image for solid color fills
					img = whiteImage.GetPointerOrNull();
				} else {
					// Invalid type: not SWImage
					SPInvalidArgument("image");
				}
			}

			imageRenderer->SetShaderType(SWImageRenderer::ShaderType::Image);

			Vector4 col = drawColorAlphaPremultiplied;
			if (legacyColorPremultiply) {
				// in legacy mode, image color is
				// non alpha-premultiplied.
				col.x *= col.w;
				col.y *= col.w;
				col.z *= col.w;
			}

			std::array<SWImageRenderer::Vertex, 4> vtx;
			vtx[0].color = col;
			vtx[1].color = col;
			vtx[2].color = col;
			vtx[3].color = col;

			vtx[0].position = MakeVector4(outTopLeft.x, outTopLeft.y, 1.0F, 1.0F);
			vtx[1].position = MakeVector4(outTopRight.x, outTopRight.y, 1.0F, 1.0F);
			vtx[2].position = MakeVector4(outBottomLeft.x, outBottomLeft.y, 1.0F, 1.0F);
			vtx[3].position = MakeVector4(outBottomRight.x, outBottomRight.y, 1.0F, 1.0F);

			Vector2 scl = {img->GetInvWidth(), img->GetInvHeight()};
			vtx[0].uv = MakeVector2(inRect.min.x, inRect.min.y) * scl;
			vtx[1].uv = MakeVector2(inRect.max.x, inRect.min.y) * scl;
			vtx[2].uv = MakeVector2(inRect.min.x, inRect.max.y) * scl;
			vtx[3].uv = MakeVector2(inRect.max.x, inRect.max.y) * scl;

			imageRenderer->DrawPolygon(img, vtx[0], vtx[1], vtx[2]);
			imageRenderer->DrawPolygon(img, vtx[1], vtx[3], vtx[2]);
		}

		void SWRenderer::DrawFilledTriangle(const spades::Vector2& v0, const spades::Vector2& v1,
                                    const spades::Vector2& v2) {
			SPADES_MARK_FUNCTION();

			EnsureValid();
			EnsureSceneNotStarted();

			imageRenderer->SetShaderType(SWImageRenderer::ShaderType::Image);

			Vector4 col = drawColorAlphaPremultiplied;
			if (legacyColorPremultiply) {
				col.x *= col.w;
				col.y *= col.w;
				col.z *= col.w;
			}

			SWImageRenderer::Vertex vtx0, vtx1, vtx2;
			vtx0.color = vtx1.color = vtx2.color = col;
			vtx0.position = MakeVector4(v0.x, v0.y, 1.0F, 1.0F);
			vtx1.position = MakeVector4(v1.x, v1.y, 1.0F, 1.0F);
			vtx2.position = MakeVector4(v2.x, v2.y, 1.0F, 1.0F);
			vtx0.uv = vtx1.uv = vtx2.uv = MakeVector2(0.0F, 0.0F);

			imageRenderer->DrawPolygon(whiteImage.GetPointerOrNull(), vtx0, vtx1, vtx2);
		}
		void SWRenderer::DrawShadedTriangle(const Vector2& v0, const Vector2& v1,
		                                    const Vector2& v2, const Vector4& c0,
		                                    const Vector4& c1, const Vector4& c2) {
			SPADES_MARK_FUNCTION();

			EnsureValid();
			EnsureSceneNotStarted();

			imageRenderer->SetShaderType(SWImageRenderer::ShaderType::Image);

			// The rasterizer takes one colour per polygon, so use the average.
			SWImageRenderer::Vertex vtx0, vtx1, vtx2;
			vtx0.color = vtx1.color = vtx2.color = (c0 + c1 + c2) * (1.0F / 3.0F);
			vtx0.position = MakeVector4(v0.x, v0.y, 1.0F, 1.0F);
			vtx1.position = MakeVector4(v1.x, v1.y, 1.0F, 1.0F);
			vtx2.position = MakeVector4(v2.x, v2.y, 1.0F, 1.0F);
			vtx0.uv = vtx1.uv = vtx2.uv = MakeVector2(0.0F, 0.0F);

			imageRenderer->DrawPolygon(whiteImage.GetPointerOrNull(), vtx0, vtx1, vtx2);
		}
		void SWRenderer::DrawShadedTriangle(const Vector2& v0, const Vector2& v1,
		                                    const Vector2& v2, const Vector4& c0,
		                                    const Vector4& c1, const Vector4& c2) {
			SPADES_MARK_FUNCTION();

			EnsureValid();
			EnsureSceneNotStarted();

			imageRenderer->SetShaderType(SWImageRenderer::ShaderType::Image);

			// The rasterizer takes one colour per polygon, so use the average.
			SWImageRenderer::Vertex vtx0, vtx1, vtx2;
			vtx0.color = vtx1.color = vtx2.color = (c0 + c1 + c2) * (1.0F / 3.0F);
			vtx0.position = MakeVector4(v0.x, v0.y, 1.0F, 1.0F);
			vtx1.position = MakeVector4(v1.x, v1.y, 1.0F, 1.0F);
			vtx2.position = MakeVector4(v2.x, v2.y, 1.0F, 1.0F);
			vtx0.uv = vtx1.uv = vtx2.uv = MakeVector2(0.0F, 0.0F);

			imageRenderer->DrawPolygon(whiteImage.GetPointerOrNull(), vtx0, vtx1, vtx2);
		}
		void SWRenderer::DrawFilledRectFade(float x0, float y0, float x1, float y1,
		                                    Vector4 color0, Vector4 color1, bool horizontal) {
			SPADES_MARK_FUNCTION();

			EnsureValid();
			EnsureSceneNotStarted();

			if (color0.w <= 0.0F && color1.w <= 0.0F)
				return; // skip fully transparent draws

			// The rectangle covers the same pixels `DrawImage` gives it: the image
			// renderer truncates the corners and fills from the first pixel up to, but
			// not including, the last one.
			auto toInt = [](float v) { return ToIntClamped(v, 65536.0F); };
			const int ix0 = toInt(x0);
			const int iy0 = toInt(y0);
			const int ix1 = toInt(x1);
			const int iy1 = toInt(y1);
			const int rectW = ix1 - ix0;
			const int rectH = iy1 - iy0;
			if (rectW <= 0 || rectH <= 0)
				return;

			const int fbW = fb->GetWidth();
			const int fbH = fb->GetHeight();
			const int minX = std::max(ix0, 0);
			const int maxX = std::min(ix1, fbW);
			const int minY = std::max(iy0, 0);
			const int maxY = std::min(iy1, fbH);
			if (minX >= maxX || minY >= maxY)
				return;

			// Interpolates the colour of one line of the gradient.
			auto shadeAt = [&](int index, int count) {
				const float t = (static_cast<float>(index) + 0.5F) / static_cast<float>(count);
				return MakePremultipliedColor(color0 + (color1 - color0) * t);
			};

			uint32_t* pixels = fb->GetPixels();
			if (horizontal) {
				// left is `color0`, right is `color1`
				std::vector<PremultipliedColor> shades(static_cast<std::size_t>(maxX - minX));
				for (int x = minX; x < maxX; x++)
					shades[static_cast<std::size_t>(x - minX)] = shadeAt(x - ix0, rectW);
				for (int y = minY; y < maxY; y++) {
					uint32_t* row = pixels + static_cast<std::size_t>(y) * fbW;
					for (int x = minX; x < maxX; x++)
						BlendPremultiplied(row[x], shades[static_cast<std::size_t>(x - minX)]);
				}
			} else {
				// top is `color0`, bottom is `color1`
				for (int y = minY; y < maxY; y++) {
					const PremultipliedColor s = shadeAt(y - iy0, rectH);
					uint32_t* row = pixels + static_cast<std::size_t>(y) * fbW;
					for (int x = minX; x < maxX; x++)
						BlendPremultiplied(row[x], s);
				}
			}
		}

		void SWRenderer::DrawFlatGameMap(const spades::AABB2& outRect,
		                                 const spades::AABB2& inRect) {
			SPADES_MARK_FUNCTION();
			EnsureValid();
			EnsureSceneNotStarted();

			if (!flatMapRenderer)
				SPRaise("DrawFlatGameMap was called without an active map.");

			DrawImage(flatMapRenderer->GetImage(), outRect, inRect);
		}

		void SWRenderer::DrawFlatGameMap(const spades::Vector2& outTopLeft,
		                                 const spades::Vector2& outTopRight,
		                                 const spades::Vector2& outBottomLeft,
		                                 const spades::AABB2& inRect) {
			SPADES_MARK_FUNCTION();
			EnsureValid();
			EnsureSceneNotStarted();

			if (!flatMapRenderer)
				SPRaise("DrawFlatGameMap was called without an active map.");

			DrawImage(flatMapRenderer->GetImage(), outTopLeft, outTopRight, outBottomLeft, inRect);
		}

		void SWRenderer::DrawModelOverlay(client::IModel& model,
		                                  const client::ModelOverlayParam& param) {
			SPADES_MARK_FUNCTION();

			EnsureInitialized();
			EnsureSceneNotStarted();

			SWModel& swModel = dynamic_cast<SWModel&>(model);
			modelRenderer->RenderOverlay(swModel, param);
		}

		void SWRenderer::FrameDone() {
			SPADES_MARK_FUNCTION();
			EnsureValid();
			EnsureSceneNotStarted();
		}

		void SWRenderer::Flip() {
			SPADES_MARK_FUNCTION();
			EnsureValid();
			EnsureSceneNotStarted();

			if (r_swStatistics) {
				double dur = renderStopwatch.GetTime();
				SPLog("==== SWRenderer Statistics ====");
				SPLog("Elapsed Time: %.3fus", dur * 1000000.0);
				SPLog("Polygon pixels drawn: %llu", imageRenderer->GetPixelsDrawn());
			}

			imageRenderer->ResetPixelStatistics();
			renderStopwatch.Reset();
			port->Swap();

			// next frame's framebuffer
			SetFramebuffer(&port->GetFramebuffer());
		}

		Handle<Bitmap> SWRenderer::ReadBitmap() {
			SPADES_MARK_FUNCTION();
			EnsureValid();
			EnsureSceneNotStarted();

			int w = fb->GetWidth();
			int h = fb->GetHeight();
			uint32_t* inPix = fb->GetPixels();
			auto bm = Handle<Bitmap>::New(w, h);
			uint32_t* outPix = bm->GetPixels();
			for (int y = 0; y < h; y++) {
				uint32_t* src = inPix + y * w;
				uint32_t* dest = outPix + (h - 1 - y) * w;
				for (int x = w; x != 0; x--) {
					auto c = *(src++);
					c = 0xFF000000 | (c & 0xFF00) | ((c & 0xFF) << 16) | ((c & 0xFF0000) >> 16);
					*(dest++) = c;
				}
			}
			return bm;
		}

		float SWRenderer::ScreenWidth() {
			SPADES_MARK_FUNCTION();
			EnsureValid();
			return static_cast<float>(fb->GetWidth());
		}

		float SWRenderer::ScreenHeight() {
			SPADES_MARK_FUNCTION();
			EnsureValid();
			return static_cast<float>(fb->GetHeight());
		}

		bool SWRenderer::BoxFrustrumCull(const AABB3& box) {
			return PlaneCullTest(frustrum[0], box) && PlaneCullTest(frustrum[1], box) &&
			       PlaneCullTest(frustrum[2], box) && PlaneCullTest(frustrum[3], box) &&
			       PlaneCullTest(frustrum[4], box) && PlaneCullTest(frustrum[5], box);
		}
		bool SWRenderer::SphereFrustrumCull(const Vector3& center, float radius) {
			for (int i = 0; i < 6; i++) {
				if (frustrum[i].GetDistanceTo(center) < -radius)
					return false;
			}
			return true;
		}

		void SWRenderer::GameMapChanged(int x, int y, int z, client::GameMap* map) {
			if (map != this->map.GetPointerOrNull())
				return;

			flatMapRenderer->SetNeedsUpdate(x, y);
		}
	} // namespace draw
} // namespace spades