/*
 Copyright (c) 2026 ZeroSpades developers.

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
 along with ZeroSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

#pragma once

#include <string>
#include <utility>
#include <vector>

#include "IRenderer.h"

namespace spades {
	namespace client {
		/**
		 * A renderer that hands every call to another one. A renderer that differs
		 * from its base in a few methods derives from it and overrides those.
		 *
		 * Every method of IRenderer is forwarded here, those with a default
		 * included: one left out would be dropped without a word.
		 */
		class ForwardingRenderer : public IRenderer {
		protected:
			Handle<IRenderer> base;

			~ForwardingRenderer() {}

		public:
			explicit ForwardingRenderer(Handle<IRenderer> base) : base(std::move(base)) {}

			void Init() override { base->Init(); }
			void Shutdown() override { base->Shutdown(); }

			Handle<IImage> RegisterImage(const char* filename) override {
				return base->RegisterImage(filename);
			}
			bool IsBuiltInImage(const char* name) override { return base->IsBuiltInImage(name); }
			std::vector<std::string> GetRegisteredFiles() override {
				return base->GetRegisteredFiles();
			}
			Handle<IModel> RegisterModel(const char* filename) override {
				return base->RegisterModel(filename);
			}
			void ClearCache() override { base->ClearCache(); }

			Handle<IImage> CreateImage(Bitmap& bmp) override { return base->CreateImage(bmp); }
			Handle<IModel> CreateModel(VoxelModel& m) override { return base->CreateModel(m); }

			void SetGameMap(stmp::optional<GameMap&> map) override { base->SetGameMap(map); }
			void SetFogDistance(float d) override { base->SetFogDistance(d); }
			void SetFogColor(Vector3 c) override { base->SetFogColor(c); }

			void StartScene(const SceneDefinition& def) override { base->StartScene(def); }
			void AddLight(const DynamicLightParam& light) override { base->AddLight(light); }
			void RenderModel(IModel& model, const ModelRenderParam& p) override {
				base->RenderModel(model, p);
			}
			void AddDebugLine(Vector3 a, Vector3 b, Vector4 color) override {
				base->AddDebugLine(a, b, color);
			}
			void AddSprite(IImage& img, Vector3 center, float radius, float rotation) override {
				base->AddSprite(img, center, radius, rotation);
			}
			void AddLongSprite(IImage& img, Vector3 p1, Vector3 p2, float radius) override {
				base->AddLongSprite(img, p1, p2, radius);
			}
			void AddImagePlane(IImage& img, Vector3 origin, Vector3 axisU,
			                   Vector3 axisV) override {
				base->AddImagePlane(img, origin, axisU, axisV);
			}
			void AddGlare(IImage& img, const GlareParam& param) override {
				base->AddGlare(img, param);
			}
			void EndScene() override { base->EndScene(); }
			Handle<Bitmap> EndSceneToBitmap() override { return base->EndSceneToBitmap(); }

			void MultiplyScreenColor(Vector3 c) override { base->MultiplyScreenColor(c); }
			void SetColor(Vector4 c) override { base->SetColor(c); }
			void SetColorAlphaPremultiplied(Vector4 c) override {
				base->SetColorAlphaPremultiplied(c);
			}

			void DrawImage(stmp::optional<IImage&> img, const Vector2& outTopLeft) override {
				base->DrawImage(img, outTopLeft);
			}
			void DrawImage(stmp::optional<IImage&> img, const AABB2& outRect) override {
				base->DrawImage(img, outRect);
			}
			void DrawImage(stmp::optional<IImage&> img, const Vector2& outTopLeft,
			               const AABB2& inRect) override {
				base->DrawImage(img, outTopLeft, inRect);
			}
			void DrawImage(stmp::optional<IImage&> img, const AABB2& outRect,
			               const AABB2& inRect) override {
				base->DrawImage(img, outRect, inRect);
			}
			void DrawImage(stmp::optional<IImage&> img, const Vector2& outTopLeft,
			               const Vector2& outTopRight, const Vector2& outBottomLeft,
			               const AABB2& inRect) override {
				base->DrawImage(img, outTopLeft, outTopRight, outBottomLeft, inRect);
			}

			void DrawFlatGameMap(const AABB2& outRect, const AABB2& inRect) override {
				base->DrawFlatGameMap(outRect, inRect);
			}
			void DrawFlatGameMap(const Vector2& outTopLeft, const Vector2& outTopRight,
			                     const Vector2& outBottomLeft, const AABB2& inRect) override {
				base->DrawFlatGameMap(outTopLeft, outTopRight, outBottomLeft, inRect);
			}

			void BeginClippingCircle(const Vector2& center, float radius) override {
				base->BeginClippingCircle(center, radius);
			}
			void EndClippingCircle() override { base->EndClippingCircle(); }
			void BeginClippingRect(const AABB2& outRect) override {
				base->BeginClippingRect(outRect);
			}
			void EndClippingRect() override { base->EndClippingRect(); }

			void DrawModelOverlay(IModel& model, const ModelOverlayParam& param) override {
				base->DrawModelOverlay(model, param);
			}

			bool IsRendererSW() const override { return base->IsRendererSW(); }
			RendererInfo GetRendererInfo() override { return base->GetRendererInfo(); }

			void FrameDone() override { base->FrameDone(); }
			void Flip() override { base->Flip(); }
			Handle<Bitmap> ReadBitmap() override { return base->ReadBitmap(); }

			float ScreenWidth() override { return base->ScreenWidth(); }
			float ScreenHeight() override { return base->ScreenHeight(); }
			float ScreenPixelRatio() override { return base->ScreenPixelRatio(); }

			void DrawFilledRectFade(float x0, float y0, float x1, float y1, Vector4 color0,
			                        Vector4 color1, bool horizontal) override {
				base->DrawFilledRectFade(x0, y0, x1, y1, color0, color1, horizontal);
			}
			void DrawFilledTriangle(const Vector2& v0, const Vector2& v1,
			                        const Vector2& v2) override {
				base->DrawFilledTriangle(v0, v1, v2);
			}
			void DrawShadedTriangle(const Vector2& v0, const Vector2& v1, const Vector2& v2,
			                        const Vector4& c0, const Vector4& c1,
			                        const Vector4& c2) override {
				base->DrawShadedTriangle(v0, v1, v2, c0, c1, c2);
			}
		};
	} // namespace client
} // namespace spades
