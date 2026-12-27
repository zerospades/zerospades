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

#pragma once

#include <array>
#include <map>
#include <memory>
#include <vector>

#include "SWFeatureLevel.h"
#include <Client/IGameMapListener.h>
#include <Client/IRenderer.h>
#include <Client/SceneDefinition.h>
#include <Core/Math.h>
#include <Core/Stopwatch.h>

namespace spades {
	namespace draw {

		class SWPort;
		class SWImageManager;
		class SWModelManager;
		class SWImageRenderer;
		class SWModelRenderer;
		class SWFlatMapRenderer;
		class SWMapRenderer;
		class SWImage;
		class SWModel;

		class SWRenderer : public client::IRenderer, public client::IGameMapListener {
			friend class SWFlatMapRenderer;
			friend class SWModelRenderer;
			friend class SWMapRenderer;

			SWFeatureLevel featureLevel;

			Handle<SWPort> port;
			Handle<client::GameMap> map;

			Handle<Bitmap> fb;
			std::vector<float> depthBuffer;
			/** The world's own colours, kept while the daylight dims the frame so that
			 * dynamic lights still light them. Empty in full daylight. */
			std::vector<uint32_t> albedoBuffer;

			std::shared_ptr<SWImageManager> imageManager;
			std::shared_ptr<SWModelManager> modelManager;
			Handle<SWImage> whiteImage;

			std::shared_ptr<SWImageRenderer> imageRenderer;
			std::shared_ptr<SWModelRenderer> modelRenderer;

			std::shared_ptr<SWFlatMapRenderer> flatMapRenderer;
			std::shared_ptr<SWMapRenderer> mapRenderer;

			struct Sprite {
				Handle<SWImage> img;
				Vector3 center;
				float radius;
				float rotation;
				Vector4 color;
			};
			std::vector<Sprite> sprites;

			// An image laid flat (see IRenderer::AddImagePlane).
			struct Plane {
				Handle<SWImage> img;
				Vector3 origin, axisU, axisV;
				Vector4 color;
			};
			std::vector<Plane> planes;

			struct LongSprite {
				Handle<SWImage> img;
				Vector3 start;
				Vector3 end;
				float radius;
				Vector4 color;
			};
			std::vector<LongSprite> longSprites;

			struct Glare {
				Handle<SWImage> img;
				client::GlareParam param;
			};
			std::vector<Glare> glares;

			struct Model {
				Handle<SWModel> model;
				client::ModelRenderParam param;
			};
			std::vector<Model> models;

			struct DynamicLight {
				client::DynamicLightParam param;
				int minX, maxX, minY, maxY;
			};
			std::vector<DynamicLight> lights;

			bool inited;
			bool sceneUsedInThisFrame;

			client::SceneDefinition sceneDef;
			std::array<Plane3, 6> frustrum;

			struct DebugLine {
				Vector3 v1, v2;
				Vector4 color;
			};

			std::vector<DebugLine> debugLines;

			float fogDistance;
			Vector3 fogColor;

			Matrix4 projectionMatrix;
			Matrix4 viewMatrix;
			Matrix4 projectionViewMatrix;

			Vector4 drawColorAlphaPremultiplied;
			bool legacyColorPremultiply;

			unsigned int lastTime;

			Stopwatch renderStopwatch;

			bool duringSceneRendering;

			void BuildProjectionMatrix();
			void BuildView();
			void BuildFrustrum();
			/** How far the view reaches from its middle, across and up: per unit
			 * of depth in a perspective view (the tangents of half the fields of
			 * view), and outright in a parallel one. */
			Vector2 ViewHalfExtent() const;

			void EnsureInitialized();
			void EnsureSceneStarted();
			void EnsureSceneNotStarted();
			void EnsureValid();

			void SetFramebuffer(Bitmap *);

			template <SWFeatureLevel> void ApplyFog();

			template <SWFeatureLevel> void ApplyDynamicLight(const DynamicLight &);

			/** How much of the light a glare at `clip` comes from the scene just drawn
			 * leaves in sight. */
			float GetGlareVisibility(const Vector4 &clip);

			/** Draws the scene's glares over the finished frame, hidden as far as the
			 * scene covers their light. This renderer can't tell the first-person
			 * view's models apart: they hide a light behind them like any other, and
			 * the glares are drawn over them. */
			void DrawGlares();

			/** Dims what is drawn so far, the world and the sky, by the daylight, keeping
			 * their colours in `albedoBuffer`. */
			void ApplyDaylight();

		protected:
			~SWRenderer();

		public:
			SWRenderer(Handle<SWPort> port, SWFeatureLevel featureLevel = DetectFeatureLevel());

			void Init() override;
			void Shutdown() override;

			Handle<client::IImage> RegisterImage(const char *filename) override;
			Handle<client::IModel> RegisterModel(const char *filename) override;

			Handle<client::IImage> CreateImage(Bitmap &) override;
			// No mipmaps are made of any image.
			Handle<client::IImage> CreateImageWithoutMipmaps(Bitmap &bmp) override {
				return CreateImage(bmp);
			}
			Handle<client::IModel> CreateModel(VoxelModel &) override;

			void ClearCache() override;

			bool IsRendererSW() const override { return true; }

			void SetGameMap(stmp::optional<client::GameMap &>) override;
			void SetFogColor(Vector3 v) override;
			void SetFogDistance(float f) override { fogDistance = f; }

			/** The colour the fog and the sky are drawn in: the Fog Colour times the
			 * daylight. */
			Vector3 GetFogColor() { return fogColor * sceneDef.daylight; }
			float GetFogDistance() { return fogDistance; }

			void StartScene(const client::SceneDefinition &) override;

			void RenderModel(client::IModel &, const client::ModelRenderParam &) override;

			void AddLight(const client::DynamicLightParam &light) override;

			void AddDebugLine(Vector3 a, Vector3 b, Vector4 color) override;

			void AddSprite(client::IImage &, Vector3 center, float radius, float rotation) override;
			void AddLongSprite(client::IImage &, Vector3 p1, Vector3 p2, float radius) override;
			void AddGlare(client::IImage &, const client::GlareParam &) override;
			void AddImagePlane(client::IImage &, Vector3 origin, Vector3 axisU,
			                   Vector3 axisV) override;

			void EndScene() override;
			Handle<Bitmap> EndSceneToBitmap() override;

			void MultiplyScreenColor(Vector3) override;

			void SetColor(Vector4) override;
			void SetColorAlphaPremultiplied(Vector4) override;

			void DrawImage(stmp::optional<client::IImage &>, const Vector2 &outTopLeft) override;
			void DrawImage(stmp::optional<client::IImage &>, const AABB2 &outRect) override;
			void DrawImage(stmp::optional<client::IImage &>, const Vector2 &outTopLeft,
			               const AABB2 &inRect) override;
			void DrawImage(stmp::optional<client::IImage &>, const AABB2 &outRect,
			               const AABB2 &inRect) override;
			void DrawImage(stmp::optional<client::IImage &>, const Vector2 &outTopLeft,
			               const Vector2 &outTopRight, const Vector2 &outBottomLeft,
			               const AABB2 &inRect) override;

			void DrawFilledTriangle(const Vector2& v0, const Vector2& v1, const Vector2& v2) override;
			void DrawShadedTriangle(const Vector2& v0, const Vector2& v1, const Vector2& v2,
			                        const Vector4& c0, const Vector4& c1,
			                        const Vector4& c2) override;
			void DrawFilledRectFade(float x0, float y0, float x1, float y1,
                            Vector4 colorTop, Vector4 colorBottom, bool horizontal) override;

			void DrawFlatGameMap(const AABB2 &outRect, const AABB2 &inRect) override;
			void DrawFlatGameMap(const Vector2 &outTopLeft, const Vector2 &outTopRight,
			                     const Vector2 &outBottomLeft, const AABB2 &inRect) override;

			// Not supported yet: drawn without the clip.
			void BeginClippingCircle(const Vector2 &, float) override {}
			void EndClippingCircle() override {}
			void BeginClippingRect(const AABB2 &) override {}
			void EndClippingRect() override {}

			void DrawModelOverlay(client::IModel &, const client::ModelOverlayParam &) override;

			void FrameDone() override;
			void Flip() override;
			Handle<Bitmap> ReadBitmap() override;

			float ScreenWidth() override;
			float ScreenHeight() override;
			float ScreenPixelRatio() override { return 1.0F; }
			float UIScale() override { return 1.0F; }

			const Matrix4 &GetProjectionMatrix() const { return projectionMatrix; }
			const Matrix4 &GetProjectionViewMatrix() const { return projectionViewMatrix; }
			const Matrix4 &GetViewMatrix() const { return viewMatrix; }

			void GameMapChanged(int x, int y, int z, client::GameMap *) override;

			const client::SceneDefinition &GetSceneDef() const { return sceneDef; }

			bool BoxFrustrumCull(const AABB3 &);
			bool SphereFrustrumCull(const Vector3 &center, float radius);
		};
	} // namespace draw
} // namespace spades
