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
 along with OpenSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

#include <atomic>
#include <cstdarg>
#include <cstdlib>

#include "GLAmbientShadowRenderer.h"
#include "GLAutoExposureFilter.h"
#include "GLBloomFilter.h"
#include "GLColorCorrectionFilter.h"
#include "GLDepthOfFieldFilter.h"
#include "GLFXAAFilter.h"
#include "GLFlatMapRenderer.h"
#include "GLFogFilter.h"
#include "GLFogFilter2.h"
#include "GLFramebufferManager.h"
#include "GLDynamicLightOcclusionMaps.h"
#include "GLDynamicLightTable.h"
#include "GLGlareRenderer.h"
#include "GLImage.h"
#include "GLImageManager.h"
#include "GLImageRenderer.h"
#include "GLLensDustFilter.h"
#include "GLLensFilter.h"
#include "GLLensFlareFilter.h"
#include "GLMapOccupancy.h"
#include "GLLongSpriteRenderer.h"
#include "GLMapRenderer.h"
#include "GLMapShadowRenderer.h"
#include "GLModel.h"
#include "GLModelManager.h"
#include "GLModelRenderer.h"
#include "GLOptimizedVoxelModel.h"
#include "GLProfiler.h"
#include "GLProgramAttribute.h"
#include "GLProgramManager.h"
#include "GLProgramUniform.h"
#include "GLRadiosityRenderer.h"
#include "GLRenderer.h"
#include "GLResampleBicubicFilter.h"
#include "GLSSAOFilter.h"
#include "GLSettings.h"
#include "GLShadowMapShader.h"
#include "GLSoftLitSpriteRenderer.h"
#include "GLSoftSpriteRenderer.h"
#include "GLSpriteRenderer.h"
#include "GLTemporalAAFilter.h"
#include "GLOptimizedVoxelModel.h"
#include "GLWaterRenderer.h"
#include "IGLDevice.h"
#include "IGLShadowMapRenderer.h"
#include <Client/GameMap.h>
#include <Core/Bitmap.h>
#include <Core/Debug.h>
#include <Core/Exception.h>
#include <Core/Settings.h>
#include <Core/Stopwatch.h>

namespace spades {
	namespace draw {
		// TODO: raise error for any calls after Shutdown().

		namespace {
			/**
			 * Stencil bit the world's own pixels are stamped with while the scene is
			 * drawn, so the x-ray pass can tell "hidden behind the world" apart from
			 * "hidden behind another model".
			 *
			 * The scene's stencil buffer is cleared with the colour and depth buffers
			 * and used by nothing else, so this bit is the whole allocation. The 2D
			 * clipping stencil runs after the scene and clears the buffer for itself.
			 */
			constexpr int kStencilBitWorld = 1 << 0;
		} // namespace

		std::uint64_t GLRenderer::NextInstanceId() {
			static std::atomic<std::uint64_t> next{1};
			return next++;
		}

		GLRenderer::GLRenderer(Handle<IGLDevice> _device)
			: device(std::move(_device)),
			  map(NULL),
			  inited(false),
			  sceneUsedInThisFrame(false),
			  programManager(NULL),
			  imageManager(NULL),
			  modelManager(NULL),
			  mapShadowRenderer(NULL),
			  mapRenderer(NULL),
			  imageRenderer(NULL),
			  flatMapRenderer(NULL),
			  modelRenderer(NULL),
			  spriteRenderer(NULL),
			  longSpriteRenderer(NULL),
			  ambientShadowRenderer(NULL),
			  radiosityRenderer(NULL),
			  cameraBlur(NULL),
			  lensDustFilter(NULL),
			  autoExposureFilter(NULL),
			  lastColorBufferTexture(0),
			  fogDistance(128.0F),
			  renderingMirror(false),
			  lastTime(0),
			  duringSceneRendering(false) {
			SPADES_MARK_FUNCTION();

			SPAssert(device);

			SPLog("GLRenderer bootstrap");

			// Report invalid settings via `SPLog`, which might be useful for diagnosis.
			settings.ValidateSettings();

			renderWidth = renderHeight = -1;

			UpdateRenderSize();

			programManager = new GLProgramManager(*device, settings);
			imageManager = new GLImageManager(*device);
			imageRenderer = new GLImageRenderer(*this);
			profiler.reset(new GLProfiler(*this));

			smoothedFogColor = MakeVector3(-1, -1, -1);

			// ready for 2d draw
			device->BlendFunc(IGLDevice::One, IGLDevice::OneMinusSrcAlpha, IGLDevice::Zero,
							  IGLDevice::One);
			device->Enable(IGLDevice::Blend, true);

			SPLog("GLRenderer started");
		}

		GLRenderer::~GLRenderer() {
			SPADES_MARK_FUNCTION();

			Shutdown();
		}

		void GLRenderer::UpdateRenderSize() {
			float renderScale = settings.r_scale;
			renderScale = Clamp(renderScale, 0.2F, 1.0F);

			int screenWidth = device->ScreenWidth();
			int screenHeight = device->ScreenHeight();

			int newRenderWidth = static_cast<int>(screenWidth * renderScale);
			int newRenderHeight = static_cast<int>(screenHeight * renderScale);

			if (newRenderWidth != renderWidth || newRenderHeight != renderHeight) {
				SPLog("Render size has changed");
				renderWidth = newRenderWidth;
				renderHeight = newRenderHeight;

				fbManager.reset(
				  new GLFramebufferManager(*device, settings, renderWidth, renderHeight));
				if (waterRenderer) {
					SPLog("Creating Water Renderer");
					waterRenderer.reset(new GLWaterRenderer(*this, map));
				}
			}
		}

		void GLRenderer::Init() {
			if (modelManager != NULL)
				return; // already initialized

			SPLog("GLRenderer initializing for 3D rendering");
			shadowMapRenderer = GLShadowMapShader::CreateShadowMapRenderer(*this);
			modelManager = new GLModelManager(*this);
			if ((int)settings.r_softParticles >= 2)
				spriteRenderer = new GLSoftLitSpriteRenderer(*this);
			else if (settings.r_softParticles)
				spriteRenderer = new GLSoftSpriteRenderer(*this);
			else
				spriteRenderer = new GLSpriteRenderer(*this);
			longSpriteRenderer = new GLLongSpriteRenderer(*this);
			glareRenderer.reset(new GLGlareRenderer(*this));
			modelRenderer = new GLModelRenderer(*this);

			// preload
			SPLog("Preloading Assets");
			GLMapRenderer::PreloadShaders(*this);
			GLOptimizedVoxelModel::PreloadShaders(*this);
			if (settings.r_water)
				GLWaterRenderer::PreloadShaders(*this);

			if (settings.r_cameraBlur)
				cameraBlur = new GLCameraBlurFilter(*this);
			if (settings.r_temporalAA)
				temporalAAFilter.reset(new GLTemporalAAFilter(*this));

			if (settings.ShouldUseFogFilter2())
				fogFilter2.reset(new GLFogFilter2(*this));
			else if (settings.r_fogShadow)
				GLFogFilter(*this);

			if (settings.r_bloom)
				lensDustFilter = new GLLensDustFilter(*this);
			if (settings.r_hdr)
				autoExposureFilter = new GLAutoExposureFilter(*this);
			if (settings.r_lensFlare)
				GLLensFlareFilter(*this);
			if (settings.r_colorCorrection)
				GLColorCorrectionFilter(*this);
			if (settings.r_fxaa)
				GLFXAAFilter(*this);
			if ((int)settings.r_scaleFilter == 2)
				GLResampleBicubicFilter(*this);
			if (settings.r_depthOfField)
				GLDepthOfFieldFilter(*this);

			device->Finish();
			SPLog("GLRenderer initialized");
		}

		void GLRenderer::Shutdown() {
			// FIXME: remove itself from map's listener

			SPLog("GLRender finalizing");
			SetGameMap(nullptr);
			temporalAAFilter.reset();
			fogFilter2.reset();
			ditherPattern = nullptr;
			delete autoExposureFilter;
			autoExposureFilter = NULL;
			delete lensDustFilter;
			lensDustFilter = NULL;
			delete radiosityRenderer;
			radiosityRenderer = NULL;
			delete flatMapRenderer;
			flatMapRenderer = NULL;
			delete mapShadowRenderer;
			mapShadowRenderer = NULL;
			delete mapRenderer;
			mapRenderer = NULL;
			waterRenderer.reset();
			mapOccupancy.reset();
			delete ambientShadowRenderer;
			ambientShadowRenderer = NULL;
			shadowMapRenderer.reset();
			delete cameraBlur;
			cameraBlur = NULL;
			delete longSpriteRenderer;
			longSpriteRenderer = NULL;
			glareRenderer.reset();
			dynamicLightOcclusionMaps.reset();
			dynamicLightTable.reset();
			delete modelRenderer;
			modelRenderer = NULL;
			delete spriteRenderer;
			spriteRenderer = NULL;
			delete imageRenderer;
			imageRenderer = NULL;
			delete modelManager;
			modelManager = NULL;
			delete programManager;
			programManager = NULL;
			delete imageManager;
			imageManager = NULL;
			fbManager.reset();
			profiler.reset();
			SPLog("GLRenderer finalized");
		}

		Handle<client::IImage> GLRenderer::RegisterImage(const char* filename) {
			SPADES_MARK_FUNCTION();
			return imageManager->RegisterImage(filename);
		}

		GLImage& GLRenderer::GetDitherPattern() {
			SPADES_MARK_FUNCTION();

			if (!ditherPattern) {
				// Gray level of each texel, row by row
				static const uint8_t levels[16] = {
				    0,   135, 33,  168,
				    204, 120, 237, 102,
				    51,  186, 15,  153,
				    255, 120, 222, 84
				};
				Handle<Bitmap> bmp = Handle<Bitmap>::New(4, 4);
				for (int i = 0; i < 16; i++)
					bmp->GetPixels()[i] = levels[i] * 0x10101U | 0xFF000000U;
				ditherPattern = GLImage::FromBitmap(*bmp, device.GetPointerOrNull());
			}
			return *ditherPattern;
		}

		bool GLRenderer::IsBuiltInImage(const char* name) { return GLImageManager::IsBuiltIn(name); }

		std::vector<std::string> GLRenderer::GetRegisteredFiles() {
			std::vector<std::string> files = imageManager->GetFiles();
			for (std::string& file : modelManager->GetFiles())
				files.push_back(std::move(file));
			return files;
		}

		Handle<client::IModel> GLRenderer::RegisterModel(const char* filename) {
			SPADES_MARK_FUNCTION();
			return modelManager->RegisterModel(filename).Cast<client::IModel>();
		}

		void GLRenderer::ClearCache() {
			SPADES_MARK_FUNCTION();
			modelManager->ClearCache();
			imageManager->ClearCache();
		}

		Handle<client::IImage> GLRenderer::CreateImage(spades::Bitmap& bmp) {
			SPADES_MARK_FUNCTION();
			return GLImage::FromBitmap(bmp, device.GetPointerOrNull()).Cast<client::IImage>();
		}

		Handle<client::IModel> GLRenderer::CreateModel(spades::VoxelModel& model) {
			SPADES_MARK_FUNCTION();
			return Handle<GLOptimizedVoxelModel>::New(&model, *this).Cast<client::IModel>();
		}

		void GLRenderer::EnsureInitialized() {
			SPADES_MARK_FUNCTION_DEBUG();
			if (modelManager == NULL)
				SPRaise("Renderer is not initialized");
		}

		void GLRenderer::SetGameMap(stmp::optional<client::GameMap&> newMap) {
			SPADES_MARK_FUNCTION();

			if (newMap)
				EnsureInitialized();

			client::GameMap* oldMap = map;

			SPLog("New map loaded; freeing old renderers...");
			delete radiosityRenderer;
			radiosityRenderer = NULL;
			delete mapRenderer;
			mapRenderer = NULL;
			delete flatMapRenderer;
			flatMapRenderer = NULL;
			delete mapShadowRenderer;
			mapShadowRenderer = NULL;
			waterRenderer.reset();
			mapOccupancy.reset();
			delete ambientShadowRenderer;
			ambientShadowRenderer = NULL;

			if (newMap) {
				SPLog("Creating new renderers...");

				SPLog("Creating Terrain Shadow Map Renderer");
				mapShadowRenderer = new GLMapShadowRenderer(*this, newMap.get_pointer());
				SPLog("Creating TerrainRenderer");
				mapRenderer = new GLMapRenderer(newMap.get_pointer(), *this);
				SPLog("Creating Minimap Renderer");
				flatMapRenderer = new GLFlatMapRenderer(*this, *newMap);
				SPLog("Creating Water Renderer");
				waterRenderer.reset(new GLWaterRenderer(*this, newMap.get_pointer()));
				SPLog("Creating Map Occupancy");
				mapOccupancy.reset(new GLMapOccupancy(*this, *newMap));

				if (settings.r_radiosity) {
					SPLog("Creating Ray-traced Ambient Occlusion Renderer");
					ambientShadowRenderer = new GLAmbientShadowRenderer(*this, *newMap);
					SPLog("Creating Relective Shadow Maps Renderer");
					radiosityRenderer = new GLRadiosityRenderer(*this, newMap.get_pointer());
				} else {
					SPLog("Radiosity is disabled");
				}

				newMap->AddListener(this);
				newMap->AddRef();
				SPLog("Created");
			} else {
				SPLog("No map loaded");
			}
			this->map = newMap.get_pointer();
			if (oldMap) {
				oldMap->RemoveListener(this);
				oldMap->Release();
			}
		}

		// 2D drawing and mouse input work in window units; the default framebuffer
		// (`device->ScreenWidth()`) is in pixels, which is more on a high-DPI display.
		float GLRenderer::ScreenWidth() {
			return static_cast<float>(device->WindowWidth());
		}
		float GLRenderer::ScreenHeight() {
			return static_cast<float>(device->WindowHeight());
		}
		float GLRenderer::ScreenPixelRatio() {
			return static_cast<float>(device->ScreenWidth()) /
			       static_cast<float>(device->WindowWidth());
		}

		client::RendererInfo GLRenderer::GetRendererInfo() {
			if (!rendererInfoCached) {
				auto toString = [](const char* s) { return std::string(s ? s : ""); };
				rendererInfo.backend = "OpenGL";
				rendererInfo.vendor = toString(device->GetString(IGLDevice::Vendor));
				rendererInfo.gpu = toString(device->GetString(IGLDevice::Renderer));
				rendererInfo.apiVersion = toString(device->GetString(IGLDevice::Version));
				rendererInfoCached = true;
			}

			client::RendererInfo info = rendererInfo;

			// Only worth reporting when the scene is rendered at a scale other than 1.
			if (renderWidth != device->ScreenWidth() || renderHeight != device->ScreenHeight()) {
				info.renderWidth = renderWidth;
				info.renderHeight = renderHeight;
			}
			return info;
		}

		void GLRenderer::SetFogColor(spades::Vector3 v) {
			fogColor = v;
			if (smoothedFogColor.x < 0.0F)
				smoothedFogColor = fogColor;
		}

		Vector3 GLRenderer::GetFogColorForSolidPass() {
			return GetFullDaylightFogColorForSolidPass() * GetDaylight();
		}

		Vector3 GLRenderer::GetFullDaylightFogColorForSolidPass() {
			if (settings.r_fogShadow && mapShadowRenderer)
				return MakeVector3(0, 0, 0);
			else
				return GetFullDaylightFogColor();
		}

#pragma mark - Resource Manager

		GLProgram* GLRenderer::RegisterProgram(const std::string& name) {
			return programManager->RegisterProgram(name);
		}

		GLShader* GLRenderer::RegisterShader(const std::string& name) {
			return programManager->RegisterShader(name);
		}

#pragma mark - Scene Intiializer

		void GLRenderer::BuildProjectionMatrix() {
			SPADES_MARK_FUNCTION();

			Matrix4 mat = sceneDef.ToOpenGLProjectionMatrix();

			// A still image skips temporal AA, so it is not jittered either.
			if (settings.r_temporalAA && temporalAAFilter && !sceneDef.stillImage) {
				float jitterX = 1.0F / GetRenderWidth();
				float jitterY = 1.0F / GetRenderHeight();
				Vector2 jitter = temporalAAFilter->GetProjectionMatrixJitter();
				jitterX *= jitter.x * 1.3F;
				jitterY *= jitter.y * 1.3F;
				mat = Matrix4::Translate(jitterX, jitterY, 0.0F) * mat;
			}

			projectionMatrix = mat;
		}

		void GLRenderer::BuildView() {
			SPADES_MARK_FUNCTION();

			viewMatrix = sceneDef.ToViewMatrix();
		}

		void GLRenderer::BuildFrustrum() {
			// far/near
			frustrum[0] = Plane3::PlaneWithPointOnPlane(sceneDef.viewOrigin, sceneDef.viewAxis[2]);
			frustrum[1] = frustrum[0].Flipped();
			frustrum[0].w -= sceneDef.zNear;
			frustrum[1].w += sceneDef.zFar;

			if (sceneDef.orthogonal) {
				// A box, not a pyramid: the sides are parallel to the line of
				// sight and stand half the view's height and width out from it.
				const float halfHeight = sceneDef.orthoHeight * 0.5F;
				const float halfWidth =
				  halfHeight * (std::tan(sceneDef.fovX * 0.5F) / std::tan(sceneDef.fovY * 0.5F));
				const Vector3& side = sceneDef.viewAxis[0];
				const Vector3& up = sceneDef.viewAxis[1];
				frustrum[2] = Plane3::PlaneWithPointOnPlane(
				  sceneDef.viewOrigin - side * halfWidth, side);
				frustrum[3] = Plane3::PlaneWithPointOnPlane(
				  sceneDef.viewOrigin + side * halfWidth, -side);
				frustrum[4] =
				  Plane3::PlaneWithPointOnPlane(sceneDef.viewOrigin - up * halfHeight, up);
				frustrum[5] =
				  Plane3::PlaneWithPointOnPlane(sceneDef.viewOrigin + up * halfHeight, -up);
				return;
			}

			float cx = cosf(sceneDef.fovX * 0.5F);
			float sx = sinf(sceneDef.fovX * 0.5F);
			float cy = cosf(sceneDef.fovY * 0.5F);
			float sy = sinf(sceneDef.fovY * 0.5F);

			frustrum[2] = Plane3::PlaneWithPointOnPlane(
			  sceneDef.viewOrigin, sceneDef.viewAxis[2] * sx - sceneDef.viewAxis[0] * cx);
			frustrum[3] = Plane3::PlaneWithPointOnPlane(
			  sceneDef.viewOrigin, sceneDef.viewAxis[2] * sx + sceneDef.viewAxis[0] * cx);
			frustrum[4] = Plane3::PlaneWithPointOnPlane(
			  sceneDef.viewOrigin, sceneDef.viewAxis[2] * sy - sceneDef.viewAxis[1] * cy);
			frustrum[5] = Plane3::PlaneWithPointOnPlane(
			  sceneDef.viewOrigin, sceneDef.viewAxis[2] * sy + sceneDef.viewAxis[1] * cy);
		}

		void GLRenderer::EnsureSceneStarted() {
			SPADES_MARK_FUNCTION_DEBUG();
			if (!duringSceneRendering)
				SPRaise("Illegal call outside of StartScene ... EndScene");
		}

		void GLRenderer::EnsureSceneNotStarted() {
			SPADES_MARK_FUNCTION_DEBUG();
			if (duringSceneRendering)
				SPRaise("Illegal call between StartScene ... EndScene");
		}

		void GLRenderer::StartScene(const client::SceneDefinition& def) {
			SPADES_MARK_FUNCTION();

			EnsureInitialized();

			if (def.radialBlur < 0.0F || def.radialBlur > 1.0F)
				SPRaise("Invalid value of radialBlur.");
			sceneDef = def;

			sceneUsedInThisFrame = true;
			duringSceneRendering = true;

			profiler->BeginFrame();

			// clear scene objects
			debugLines.clear();
			spriteRenderer->Clear();
			longSpriteRenderer->Clear();
			glareRenderer->Clear();
			modelRenderer->Clear();
			lights.clear();

			device->DepthMask(true);

			BuildProjectionMatrix();
			BuildView();
			BuildFrustrum();

			projectionViewMatrix = projectionMatrix * viewMatrix;

			if (settings.r_srgb)
				device->Enable(IGLDevice::FramebufferSRGB, true);
		}

#pragma mark - Add Scene Objects

		void GLRenderer::RenderModel(client::IModel& model, const client::ModelRenderParam& param) {
			SPADES_MARK_FUNCTION();

			GLModel& glModel = dynamic_cast<GLModel&>(model);

			EnsureInitialized();
			EnsureSceneStarted();

			// TODO: early frustrum cull?

			modelRenderer->AddModel(&glModel, param);
		}

		void GLRenderer::AddLight(const client::DynamicLightParam& light) {
			if (!settings.r_dlights)
				return;

			GLDynamicLight glLight(light);

			// A spotlight pointing away from the view lights nothing in it.
			Vector3 center;
			float radius;
			glLight.GetBoundingSphere(center, radius);
			if (!SphereFrustrumCull(center, radius))
				return;

			EnsureInitialized();
			EnsureSceneStarted();

			// The table lists this frame's lights in the order they were added.
			glLight.SetTableRow(lights.size());
			lights.push_back(std::move(glLight));
		}

		void GLRenderer::AddDebugLine(spades::Vector3 a, spades::Vector3 b, spades::Vector4 color) {
			DebugLine line = {a, b, color};

			EnsureInitialized();
			EnsureSceneStarted();

			debugLines.push_back(line);
		}

		void GLRenderer::AddSprite(client::IImage& img,
			spades::Vector3 center, float radius, float rotation) {
			SPADES_MARK_FUNCTION_DEBUG();

			GLImage& glImage = dynamic_cast<GLImage&>(img);

			if (!SphereFrustrumCull(center, radius * 1.5F))
				return;

			EnsureInitialized();
			EnsureSceneStarted();

			spriteRenderer->Add(&glImage, center, radius, rotation, drawColorAlphaPremultiplied);
		}

		void GLRenderer::AddLongSprite(client::IImage& img, spades::Vector3 p1, spades::Vector3 p2,
									   float radius) {
			SPADES_MARK_FUNCTION_DEBUG();

			GLImage& glImage = dynamic_cast<GLImage&>(img);

			EnsureInitialized();
			EnsureSceneStarted();

			longSpriteRenderer->Add(&glImage, p1, p2, radius, drawColorAlphaPremultiplied);
		}

		void GLRenderer::AddGlare(client::IImage& img, const client::GlareParam& param) {
			SPADES_MARK_FUNCTION_DEBUG();

			GLImage& glImage = dynamic_cast<GLImage&>(img);

			EnsureInitialized();
			EnsureSceneStarted();

			glareRenderer->Add(glImage, param);
		}

		void GLRenderer::AddImagePlane(client::IImage& img, Vector3 origin, Vector3 axisU,
		                               Vector3 axisV) {
			SPADES_MARK_FUNCTION_DEBUG();

			GLImage& glImage = dynamic_cast<GLImage&>(img);

			EnsureInitialized();
			EnsureSceneStarted();

			// Drawn with the long sprites: the same program takes world-space
			// corners, in the same blended, depth-tested pass.
			longSpriteRenderer->AddPlane(&glImage, origin, axisU, axisV,
			                             drawColorAlphaPremultiplied);
		}

#pragma mark - Scene Finalizer

		struct DebugLineVertex {
			float x, y, z;
			float r, g, b, a;
			static DebugLineVertex Create(Vector3 v, Vector4 col) {
				DebugLineVertex vv = {v.x, v.y, v.z, col.x, col.y, col.z, col.w};
				return vv;
			}
		};
		void GLRenderer::RenderDebugLines() {
			SPADES_MARK_FUNCTION();

			if (debugLines.empty())
				return;

			// build vertices
			std::vector<DebugLineVertex> vertices;
			vertices.resize(debugLines.size() * 2);

			for (size_t i = 0, j = 0; i < debugLines.size(); i++) {
				const DebugLine& line = debugLines[i];
				vertices[j++] = DebugLineVertex::Create(line.v1, line.color);
				vertices[j++] = DebugLineVertex::Create(line.v2, line.color);
			}

			GLProgram* program = RegisterProgram("Shaders/OpenGL/Basic.program");
			program->Use();

			static GLProgramAttribute positionAttribute("positionAttribute");
			static GLProgramAttribute colorAttribute("colorAttribute");

			positionAttribute(program);
			colorAttribute(program);

			device->VertexAttribPointer(positionAttribute(), 3, IGLDevice::FloatType, false,
										sizeof(DebugLineVertex), vertices.data());
			device->VertexAttribPointer(colorAttribute(), 4, IGLDevice::FloatType, false,
										sizeof(DebugLineVertex),
										(const char*)vertices.data() + sizeof(float) * 3);

			device->EnableVertexAttribArray(positionAttribute(), true);
			device->EnableVertexAttribArray(colorAttribute(), true);

			static GLProgramUniform projectionViewMatrix("projectionViewMatrix");
			projectionViewMatrix(program);
			projectionViewMatrix.SetValue(GetProjectionViewMatrix());

			device->DrawArrays(IGLDevice::Lines, 0, static_cast<IGLDevice::Sizei>(vertices.size()));

			device->EnableVertexAttribArray(positionAttribute(), false);
			device->EnableVertexAttribArray(colorAttribute(), false);
		}

		void GLRenderer::RenderObjects(bool mirror) {
			// draw opaque objects, and do dynamic lighting
			device->Enable(IGLDevice::DepthTest, true);
			device->Enable(IGLDevice::Texture2D, true);
			device->Enable(IGLDevice::Blend, false);

			bool needsDepthPrepass = settings.r_depthPrepass || settings.r_ssao;
			bool needsFullDepthPrepass = settings.r_ssao;

			GLFramebufferManager::BufferHandle ssaoBuffer;

			if (needsDepthPrepass) {
				{
					GLProfiler::Context p(*profiler, "Depth-only Prepass");

					device->DepthFunc(IGLDevice::Less);

					if (!sceneDef.skipWorld && mapRenderer)
						mapRenderer->Prerender();
					if (needsFullDepthPrepass)
						modelRenderer->Prerender(false);
				}

				if (needsFullDepthPrepass) {
					// Under MSAA the prepass rendered into the multisampled depth buffer,
					// but SSAO samples the single-sample depth texture. Resolve it now (while
					// depth writes are still enabled) so SSAO reads this frame's depth instead
					// of a stale one — the cause of the fog+SSAO+MSAA shadow-through-walls bug.
					GetFramebufferManager()->ResolveDepth();

					{
						GLProfiler::Context p(*profiler, "Screen Space Ambient Occlusion");

						device->DepthMask(false);
						device->Enable(IGLDevice::DepthTest, false);
						device->Enable(IGLDevice::CullFace, false);

						ssaoBuffer = GLSSAOFilter(*this).Filter();
						ssaoBufferTexture = ssaoBuffer.GetTexture();

						device->BindTexture(IGLDevice::Texture2D, ssaoBufferTexture);
						device->TexParamater(IGLDevice::Texture2D, IGLDevice::TextureMagFilter,
											 IGLDevice::Nearest);
						device->TexParamater(IGLDevice::Texture2D, IGLDevice::TextureMinFilter,
											 IGLDevice::Nearest);

						device->DepthMask(true);
						device->Enable(IGLDevice::DepthTest, true);
						device->Enable(IGLDevice::CullFace, true);
					}

					GetFramebufferManager()->PrepareSceneRendering();
				}
			}

			{
				GLProfiler::Context p(*profiler, "Sunlight Pass");

				device->DepthFunc(IGLDevice::LessOrEqual);

				// Keep the stencil bit RenderXRayPass reads equal to "the world is the
				// nearest surface here": the world sets it where its fragments land, and
				// every model clears it again where it lands in front. Without the
				// second half, a model standing against a wall would leave the bit set
				// under itself, and the x-ray would draw that model's own hidden parts
				// over its visible body.
				//
				// A model in front of a revealed one therefore hides the reveal, the
				// first-person weapon included: what the x-ray sees through is the
				// world, not everything. Exempting the weapon would only hold where no
				// depth prepass runs — with one, the world never reaches the pixels the
				// weapon covers — so the reveal would come and go with an unrelated
				// graphics setting.
				const bool stampWorld = !sceneDef.skipWorld && mapRenderer;
				if (stampWorld) {
					device->Enable(IGLDevice::StencilTest, true);
					device->StencilMask(kStencilBitWorld);
					device->StencilFunc(IGLDevice::Always, kStencilBitWorld, 0xFF);
					device->StencilOp(IGLDevice::Keep, IGLDevice::Keep, IGLDevice::Replace);

					mapRenderer->RenderSunlightPass();

					device->StencilFunc(IGLDevice::Always, 0, 0xFF);
				}

				modelRenderer->RenderSunlightPass(false);

				if (stampWorld) {
					// Back to the open mask this renderer rests at: with the test off
					// nothing writes to the stencil buffer anyway, and a mask left
					// closed would silently swallow the next clear of it.
					device->Enable(IGLDevice::StencilTest, false);
					device->StencilMask(0xFF);
				}
			}

			if (needsFullDepthPrepass) {
				device->BindTexture(IGLDevice::Texture2D, ssaoBufferTexture);
				device->TexParamater(IGLDevice::Texture2D, IGLDevice::TextureMagFilter,
									 IGLDevice::Linear);
				device->TexParamater(IGLDevice::Texture2D, IGLDevice::TextureMinFilter,
									 IGLDevice::Linear);
				ssaoBuffer.Release();
			}

			if (settings.r_dlights) {
				GLProfiler::Context p(*profiler, "Dynamic Light Pass [%d light(s)]",
									  (int)lights.size());

				++dynamicLightPass;

				device->DepthFunc(IGLDevice::Equal);
				// Only the surfaces already in the depth buffer are lit, so it is not
				// written: the GPU can then reject hidden fragments before shading them.
				device->DepthMask(false);
				device->Enable(IGLDevice::Blend, true);
				device->BlendFunc(IGLDevice::SrcAlpha, IGLDevice::One, IGLDevice::Zero,
								  IGLDevice::One);

				if (!sceneDef.skipWorld && mapRenderer)
					mapRenderer->RenderDynamicLightPass(lights);
				modelRenderer->RenderDynamicLightPass(lights);

				device->Enable(IGLDevice::Blend, false);
				device->DepthMask(true);
			}

			if ((settings.r_outlines || sceneDef.forceOutlines) && !mirror) {
				GLProfiler::Context p(*profiler, "Outline Pass");

				device->DepthFunc(IGLDevice::Less);
				device->Enable(IGLDevice::CullFace, true);
				device->CullFaceMode(IGLDevice::Front);
				device->Enable(IGLDevice::PolygonOffsetLine, true);
				// Front faces are culled above, so only back faces rasterize; use
				// FRONT_AND_BACK (the only value accepted by a core profile — GL_BACK
				// raises GL_INVALID_ENUM every frame on macOS) for the same result.
				device->PolygonMode(IGLDevice::FrontAndBack, IGLDevice::Line);
				device->PolygonOffset(1.0F, 1.0F);
				device->LineWidth(2.0F);

				if (!sceneDef.skipWorld && mapRenderer)
					mapRenderer->RenderOutlinePass();
				modelRenderer->RenderOutlinePass();

				device->CullFaceMode(IGLDevice::Back);
				// Restore CullFace to the renderer's resting (disabled) state — the
				// pass enabled it above but previously never restored the enable,
				// leaking cull state into whatever ran next.
				device->Enable(IGLDevice::CullFace, false);
				device->Enable(IGLDevice::PolygonOffsetLine, false);
				device->PolygonMode(IGLDevice::FrontAndBack, IGLDevice::Fill);
				device->PolygonOffset(0.0F, 0.0F);
				device->LineWidth(1.0F);
			}
		}

		void GLRenderer::RenderXRayPass() {
			SPADES_MARK_FUNCTION();

			GLProfiler::Context p(*profiler, "X-Ray Pass");

			// `Greater` keeps exactly the fragments something else is already in front
			// of, and the stencil narrows that to the fragments hidden by the world
			// itself, so a model is not revealed through another model.
			device->Enable(IGLDevice::StencilTest, true);
			device->StencilMask(0x0);
			device->StencilFunc(IGLDevice::Equal, kStencilBitWorld, kStencilBitWorld);
			device->StencilOp(IGLDevice::Keep, IGLDevice::Keep, IGLDevice::Keep);

			// Depth writes stay off: this is a second look at models the scene has
			// already drawn, and it must not push the depth buffer around.
			device->Enable(IGLDevice::DepthTest, true);
			device->DepthFunc(IGLDevice::Greater);
			device->DepthMask(false);

			device->Enable(IGLDevice::CullFace, true);
			device->Enable(IGLDevice::Blend, true);
			device->BlendFunc(IGLDevice::SrcAlpha, IGLDevice::OneMinusSrcAlpha,
							  IGLDevice::Zero, IGLDevice::One);

			modelRenderer->RenderXRayPass();

			device->Enable(IGLDevice::StencilTest, false);
			device->StencilMask(0xFF);
			device->DepthFunc(IGLDevice::Less);
			device->DepthMask(true);
			device->Enable(IGLDevice::Blend, false);
			device->Enable(IGLDevice::CullFace, false);
		}

		void GLRenderer::RenderGhosts() {
			// Run a depth-only pass so that for each pixel, objects are drawn only once
			{
				GLProfiler::Context p(*profiler, "Depth-only Prepass");

				device->DepthFunc(IGLDevice::Less);
				modelRenderer->Prerender(true);
			}

			// Run a color pass
			{
				GLProfiler::Context p(*profiler, "Ghost Pass");

				device->DepthMask(false);
				device->DepthFunc(IGLDevice::Equal);

				device->Enable(IGLDevice::Blend, true);
				device->BlendFunc(IGLDevice::SrcAlpha, IGLDevice::OneMinusSrcAlpha, IGLDevice::Zero,
								  IGLDevice::One);

				modelRenderer->RenderSunlightPass(true);
			}

			device->DepthMask(true);
			device->DepthFunc(IGLDevice::Less);
			device->Enable(IGLDevice::Blend, false);
			device->Enable(IGLDevice::CullFace, false);
		}

		Handle<Bitmap> GLRenderer::EndSceneToBitmap() {
			// The scene is drawn into the frame as any is; finishing the frame
			// brings it, filtered, to where `ReadBitmap` reads from.
			EndScene();
			FrameDone();
			return ReadBitmap();
		}

		/**
		 * Filters that read neighbouring pixels or earlier frames, or draw over
		 * the image. Skipped for a still image, so a filter added here needs no
		 * check of its own.
		 */
		void GLRenderer::ApplyNonLocalFilters(GLColorBuffer& handle) {
			if (settings.r_depthOfField &&
				(sceneDef.depthOfFieldFocalLength > 0.0F || sceneDef.blurVignette > 0.0F)) {
				GLProfiler::Context p(*profiler, "Depth of Field");
				handle = GLDepthOfFieldFilter(*this).Filter(
				  handle, sceneDef.depthOfFieldFocalLength, sceneDef.blurVignette,
				  sceneDef.globalBlur, sceneDef.depthOfFieldNearBlurStrength,
				  sceneDef.depthOfFieldFarBlurStrength);
			}

			if (settings.r_cameraBlur && !sceneDef.denyCameraBlur) {
				if (!cameraBlur)
					cameraBlur = new GLCameraBlurFilter(*this);

				GLProfiler::Context p(*profiler, "Camera Blur");
				// FIXME: better (correctly constructed) radial blur algorithm
				handle = cameraBlur->Filter(
				  handle, std::min(settings.r_cameraBlur * 0.2F, 1.0F), sceneDef.radialBlur);
			}

			if (settings.r_temporalAA) {
				if (!temporalAAFilter)
					temporalAAFilter.reset(new GLTemporalAAFilter(*this));

				GLProfiler::Context p(*profiler, "TXAA");
				handle = temporalAAFilter->Filter(handle, settings.r_fxaa);
			}

			if (settings.r_bloom) {
				GLProfiler::Context p(*profiler, "Bloom");
				handle = lensDustFilter->Filter(handle);
			}

			// Do r_fxaa before lens filter so that color aberration looks nice.
			if (settings.r_fxaa) {
				GLProfiler::Context p(*profiler, "FXAA");
				handle = GLFXAAFilter(*this).Filter(handle);
			}

			if (settings.r_lensFlare) {
				GLProfiler::Context p(*profiler, "Lens Flare");
				device->BindFramebuffer(IGLDevice::Framebuffer, handle.GetFramebuffer());
				GLLensFlareFilter(*this).Draw();
			}

			if (settings.r_lensFlare && settings.r_lensFlareDynamic) {
				GLProfiler::Context p(*profiler, "Dynamic Light Lens Flare");
				GLLensFlareFilter lensFlareRenderer(*this);
				device->BindFramebuffer(IGLDevice::Framebuffer, handle.GetFramebuffer());
				for (const auto& light : lights) {
					const auto& param = light.GetParam();
					if (!param.useLensFlare)
						continue;

					Vector3 color = param.color * 0.6F;
					{
						// distance attenuation
						float rad = (param.origin - sceneDef.viewOrigin).GetSquaredLength();
						rad /= param.radius * param.radius * 18.0F;
						if (rad > 1.0F)
							continue;
						color *= 1.0F - rad;
					}

					if (param.type == client::DynamicLightTypeSpotlight) { // spotlight
						Vector3 diff = (sceneDef.viewOrigin - param.origin).Normalize();
						Vector3 lightDir = param.spotAxis[2];
						lightDir = lightDir.Normalize();
						float cosVal = Vector3::Dot(diff, lightDir);
						float minCosVal = cosf(param.spotAngle * 0.5F);
						if (cosVal < minCosVal)
							continue; // out of range

						color *= (cosVal - minCosVal) / (1.0F - minCosVal);
					}

					// view cull
					if (Vector3::Dot(sceneDef.viewAxis[2], (param.origin - sceneDef.viewOrigin)) < 0.0F)
						continue;

					lensFlareRenderer.Draw(param.origin - sceneDef.viewOrigin, true, color, false);
				}
			}
		}

		/**
		 * Filters that take each pixel alone. They also run for a still image,
		 * so one added here must not read neighbouring pixels, and must leave
		 * its state unchanged when `dt` is 0.
		 */
		void GLRenderer::ApplyPerPixelFilters(GLColorBuffer& handle, float dt) {
			// FIXME: these passes should be combined for lower VRAM bandwidth usage

			if (settings.r_hdr) {
				GLProfiler::Context p(*profiler, "Auto Exposure and Gamma Correction");
				handle = autoExposureFilter->Filter(handle, dt);
			}

			if (settings.r_colorCorrection) {
				GLProfiler::Context p(*profiler, "Color Correction");

				// The fog as the scene shows it: none at night, where there is neither
				// a haze to sharpen through nor a tint to correct. Sharpening a dark
				// scene as if it were hazy picks out every speck on the ground.
				const Vector3 sceneFogColor = GetFogColor();

				Vector3 tint = smoothedFogColor + MakeVector3(1, 1, 1) * 0.5F;
				tint = MakeVector3(1, 1, 1) / tint;
				tint = Mix(tint, MakeVector3(1, 1, 1), 0.2F);
				tint *= 1.0F / std::min(std::min(tint.x, tint.y), tint.z);

				float fogLuminance =
				  (sceneFogColor.x + sceneFogColor.y + sceneFogColor.z) * (1.0F / 3.0F);
				if (settings.ShouldUseFogFilter2()) {
					// `GLFogFilter2` adds a GI factor, so the fog receives some light
					// even if the fog color is set to dark.
					fogLuminance = fogLuminance * 0.9F + 0.2F;
				}

				float exposure = powf(2.0F, (float)settings.r_exposureValue * 0.5F);
				handle = GLColorCorrectionFilter(*this).Filter(handle, tint * exposure, fogLuminance);

				// update smoothed fog color
				if (!sceneDef.stillImage)
					smoothedFogColor = Mix(smoothedFogColor, sceneFogColor, 0.002F);
			}
		}

		void GLRenderer::EndScene() {
			SPADES_MARK_FUNCTION();

			EnsureInitialized();
			EnsureSceneStarted();

			GLProfiler::Context pRoot(*profiler, "EndScene");

			// A still image takes no time: nothing adapts to it or moves on.
			float dt = 0.0F;
			if (!sceneDef.stillImage) {
				dt = Clamp((float)(sceneDef.time - lastTime) / 1000.0F, 0.0F, 0.1F);
				lastTime = sceneDef.time;
			}

			duringSceneRendering = false;
			renderingMirror = false;

			{
				GLProfiler::Context p(*profiler, "Upload Dynamic Data");

				if (mapShadowRenderer)
					mapShadowRenderer->Update();
				if (ambientShadowRenderer)
					ambientShadowRenderer->Update();
				if (mapOccupancy)
					mapOccupancy->Update();
				if (settings.r_dlights) {
					// Made on first use: they need float textures, which nothing else
					// asks for unless HDR is on.
					if (!dynamicLightTable)
						dynamicLightTable.reset(new GLDynamicLightTable(*device));
					if (!dynamicLightOcclusionMaps)
						dynamicLightOcclusionMaps.reset(new GLDynamicLightOcclusionMaps(*this));
					dynamicLightTable->Update(lights, mapOccupancy != nullptr);
				}
				if (radiosityRenderer)
					radiosityRenderer->Update();
				if (mapRenderer)
					mapRenderer->Realize();
			}

			if (settings.r_srgb)
				device->Enable(IGLDevice::FramebufferSRGB, false);

			{
				GLProfiler::Context p(*profiler, "Dynamic Light Occlusion Maps");
				if (settings.r_dlights)
					dynamicLightOcclusionMaps->Render(lights, *dynamicLightTable);
			}

			// build shadowmap
			{
				GLProfiler::Context p(*profiler, "Shadow Map Pass");

				device->Enable(IGLDevice::DepthTest, true);
				device->DepthFunc(IGLDevice::Less);

				if (shadowMapRenderer)
					shadowMapRenderer->Render();
			}

			fbManager->PrepareSceneRendering();

			if (settings.r_srgb)
				device->Enable(IGLDevice::FramebufferSRGB, true);

			Vector3 bgCol;

			device->ClearDepth(1.0F);
			device->DepthRange(0.0F, 1.0F);

			if ((int)settings.r_water >= 2 && !sceneDef.skipWater) {
				// for Water 2 (r_water >= 2), we need to render reflection
				try {
					// render mirrored scene
					renderingMirror = true;

					IGLDevice::UInteger occQu = waterRenderer
						? waterRenderer->GetOcclusionQuery() : 0;

					// save normal matrices
					Matrix4 view;
					view = viewMatrix * Matrix4::Translate(0, 0, 63);
					view = view * Matrix4::Scale(1, 1, -1);
					view = view * Matrix4::Translate(0, 0, -63);

					std::swap(view, viewMatrix);
					projectionViewMatrix = projectionMatrix * viewMatrix;

					if (occQu) {
						fbManager->ClearMirrorTexture(GetFogColor());
						device->BeginConditionalRender(occQu, IGLDevice::QueryWait);
					}

					bgCol = GetFogColorForSolidPass();
					if (settings.r_hdr)
						bgCol *= bgCol; // linearlize

					{
						GLProfiler::Context p(*profiler, "Clear (Mirrored Scene)");

						device->ClearColor(bgCol.x, bgCol.y, bgCol.z, 1.0F);
						device->Clear(
						  (IGLDevice::Enum)(IGLDevice::ColorBufferBit | IGLDevice::DepthBufferBit |
											IGLDevice::StencilBufferBit));
					}

					device->FrontFace(IGLDevice::CCW);

					// render mirrored objects
					{
						GLProfiler::Context p(*profiler, "Mirrored Objects");
						RenderObjects(true);
					}

					// restore matrices
					std::swap(view, viewMatrix);
					projectionViewMatrix = projectionMatrix * viewMatrix;

					if (settings.r_fogShadow && mapShadowRenderer) {
						GLProfiler::Context p(*profiler, "Volumetric Fog");

						GLFramebufferManager::BufferHandle handle;
						handle = fbManager->StartPostProcessing();
						if (settings.ShouldUseFogFilter2()) {
							if (!fogFilter2)
								fogFilter2.reset(new GLFogFilter2(*this));

							handle = fogFilter2->Filter(handle);
						} else {
							handle = GLFogFilter(*this).Filter(handle);
						}
						fbManager->CopyToMirrorTexture(handle.GetFramebuffer());
					} else {
						fbManager->CopyToMirrorTexture();
					}

					if (occQu)
						device->EndConditionalRender();

					renderingMirror = false;
				} catch (...) {
					renderingMirror = false;
					throw;
				}
			}

			// render non-mirrored scene
			bgCol = sceneDef.hasBackdrop ? sceneDef.backdrop : GetFogColorForSolidPass();
			if (settings.r_hdr)
				bgCol *= bgCol;	 // linearlize

			{
				GLProfiler::Context p(*profiler, "Clear (Non-mirrored Scene)");

				device->ClearColor(bgCol.x, bgCol.y, bgCol.z, 1.0F);
				device->Clear(
				  (IGLDevice::Enum)(IGLDevice::ColorBufferBit | IGLDevice::DepthBufferBit |
									IGLDevice::StencilBufferBit));
			}

			device->FrontFace(IGLDevice::CW);

			// render non-mirrored objects
			{
				GLProfiler::Context p(*profiler, "Non-mirrored Objects");
				RenderObjects();
			}

			device->Enable(IGLDevice::CullFace, false);
			if (settings.r_water && waterRenderer && !sceneDef.skipWater) {
				GLProfiler::Context p(*profiler, "Water");
				waterRenderer->Update(dt);
				waterRenderer->Render(lights);
			}

			{
				GLProfiler::Context p(*profiler, "Debug Line");
				device->DepthFunc(IGLDevice::Less);
				device->Enable(IGLDevice::DepthTest, true);
				device->Enable(IGLDevice::Blend, true);
				device->BlendFunc(IGLDevice::SrcAlpha, IGLDevice::OneMinusSrcAlpha);
				RenderDebugLines();
				device->Enable(IGLDevice::Blend, false);
			}

			// Revealing a player has no meaning in a mirror's reflection of them, so
			// this runs on the real scene alone, once everything that can hide them has
			// been drawn.
			if (sceneDef.allowPlayerXRay)
				RenderXRayPass();

			{
				GLProfiler::Context p(*profiler, "Ghosts");
				RenderGhosts();
			}

			device->Enable(IGLDevice::Blend, true);
			device->DepthMask(false);

			if (!settings.r_softParticles) { // softparticle is a part of postprocess
				GLProfiler::Context p(*profiler, "Particles");

				device->BlendFunc(IGLDevice::One, IGLDevice::OneMinusSrcAlpha, IGLDevice::Zero,
								  IGLDevice::One);

				spriteRenderer->Render();
			}

			{
				GLProfiler::Context p(*profiler, "Long Particles");

				device->BlendFunc(IGLDevice::One, IGLDevice::OneMinusSrcAlpha, IGLDevice::Zero,
								  IGLDevice::One);

				longSpriteRenderer->Render();
			}

			device->Enable(IGLDevice::DepthTest, false);

			GLFramebufferManager::BufferHandle handle;
			{
				GLProfiler::Context p(*profiler, "Post-process");

				// now process the non-multisampled buffer.
				// depth buffer is also can be read
				{
					GLProfiler::Context p(*profiler, "Preparation");
					handle = fbManager->StartPostProcessing();
				}

				if (settings.r_fogShadow && mapShadowRenderer) {
					GLProfiler::Context p(*profiler, "Volumetric Fog");
					if (settings.ShouldUseFogFilter2()) {
						if (!fogFilter2)
							fogFilter2.reset(new GLFogFilter2(*this));

						handle = fogFilter2->Filter(handle);
					} else {
						handle = GLFogFilter(*this).Filter(handle);
					}
				}
				device->BindFramebuffer(IGLDevice::Framebuffer, handle.GetFramebuffer());

				if (settings.r_softParticles) { // softparticle is a part of postprocess
					GLProfiler::Context p(*profiler, "Soft Particle");
					device->BlendFunc(IGLDevice::One, IGLDevice::OneMinusSrcAlpha, IGLDevice::Zero,
									  IGLDevice::One);
					spriteRenderer->Render();
				}

				device->BlendFunc(IGLDevice::SrcAlpha, IGLDevice::OneMinusSrcAlpha, IGLDevice::Zero,
								  IGLDevice::One);

				// A still image skips these (see `SceneDefinition::stillImage`).
				if (!sceneDef.stillImage)
					ApplyNonLocalFilters(handle);
				ApplyPerPixelFilters(handle, dt);
			}

			// Resample the rendered image using a non-trivial filter if such
			// a filter is selected.
			int scaleFilter = settings.r_scaleFilter;
			if (scaleFilter == 0) {
				// Nearest neighbor - trivial
			} else if (scaleFilter == 1) {
				// Bi-linear - trivial
			} else if (scaleFilter == 2) {
				// Bi-cubic - non-trivial. It softens even at 1:1, which a still image skips.
				const bool resizes = GetRenderWidth() != device->ScreenWidth() ||
				                     GetRenderHeight() != device->ScreenHeight();
				if (resizes || !sceneDef.stillImage)
					handle = GLResampleBicubicFilter{*this}.Filter(
						handle, device->ScreenWidth(), device->ScreenHeight());
				scaleFilter = 0;
			} else {
				// I don't know this filter.
				scaleFilter = 1;
			}

			if (settings.r_srgb && settings.r_srgb2D) {
				// in gamma corrected mode,
				// 2d drawings are done on gamma-corrected FB
				// see also: FrameDone
				// TODO: Handle the case where `scaleFilter == 0`
				lastColorBufferTexture = handle.GetTexture();
				device->BindFramebuffer(IGLDevice::Framebuffer, handle.GetFramebuffer());
				device->Enable(IGLDevice::FramebufferSRGB, true);
			} else {
				// copy buffer to WM given framebuffer
				float sw = ScreenWidth();
				float sh = ScreenHeight();

				if (settings.r_srgb)
					device->Enable(IGLDevice::FramebufferSRGB, false);

				GLProfiler::Context p(*profiler, "Copying to WM-given Framebuffer");

				if (scaleFilter == 0) {
					// Temporarily change the texture filter to NN
					device->BindTexture(IGLDevice::Texture2D, handle.GetTexture());
					device->TexParamater(IGLDevice::Texture2D, IGLDevice::TextureMagFilter,
										 IGLDevice::Nearest);
					device->TexParamater(IGLDevice::Texture2D, IGLDevice::TextureMinFilter,
										 IGLDevice::Nearest);
				}

				// The viewport covers the framebuffer in pixels; the quad below is
				// placed in 2D units (sw x sh), which the image renderer maps onto it.
				device->BindFramebuffer(IGLDevice::Framebuffer, 0);
				device->Enable(IGLDevice::Blend, false);
				device->Viewport(0, 0, device->ScreenWidth(), device->ScreenHeight());

				Handle<GLImage> image(new GLImage(handle.GetTexture(), device.GetPointerOrNull(),
												  static_cast<float>(handle.GetWidth()),
												  static_cast<float>(handle.GetHeight()), false), false);
				SetColorAlphaPremultiplied(MakeVector4(1, 1, 1, 1));
				DrawImage(*image, AABB2(0, sh, sw, -sh));
				imageRenderer->Flush();

				if (scaleFilter == 0) {
					// Reset the texture filter
					device->BindTexture(IGLDevice::Texture2D, handle.GetTexture());
					device->TexParamater(IGLDevice::Texture2D, IGLDevice::TextureMagFilter,
										 IGLDevice::Linear);
					device->TexParamater(IGLDevice::Texture2D, IGLDevice::TextureMinFilter,
										 IGLDevice::Linear);
				}
			}

			handle.Release();
			fbManager->MakeSureAllBuffersReleased();

			// model renderer must be cleared because
			// GLModelRenderer::Clear accesses added model and
			// some models might be deleted before the next frame
			modelRenderer->Clear();

			// prepare for 2d drawing
			Prepare2DRendering(true);

			// The glares go onto the finished frame like the 2D drawing that follows,
			// with the scene's depth still there to hide them behind what is in front of
			// their light and to keep the first-person view on top.
			{
				GLProfiler::Context p(*profiler, "Glare");
				glareRenderer->Render();
			}
		}

		void GLRenderer::MultiplyScreenColor(spades::Vector3 color) {
			SPADES_MARK_FUNCTION();

			EnsureSceneNotStarted();
			imageRenderer->Flush();

			device->BlendFunc(IGLDevice::Zero, IGLDevice::SrcColor, IGLDevice::Zero,
							  IGLDevice::One);

			Vector4 col = {color.x, color.y, color.z, 1};

			// build vertices
			DebugLineVertex vertices[4];

			vertices[0] = DebugLineVertex::Create(MakeVector3(-1, -1, 0), col);
			vertices[1] = DebugLineVertex::Create(MakeVector3(1, -1, 0), col);
			vertices[2] = DebugLineVertex::Create(MakeVector3(1, 1, 0), col);
			vertices[3] = DebugLineVertex::Create(MakeVector3(-1, 1, 0), col);

			GLProgram* program = RegisterProgram("Shaders/OpenGL/Basic.program");
			program->Use();

			static GLProgramAttribute positionAttribute("positionAttribute");
			static GLProgramAttribute colorAttribute("colorAttribute");

			positionAttribute(program);
			colorAttribute(program);

			device->VertexAttribPointer(positionAttribute(), 3, IGLDevice::FloatType, false,
										sizeof(DebugLineVertex), vertices);
			device->VertexAttribPointer(colorAttribute(), 4, IGLDevice::FloatType, false,
										sizeof(DebugLineVertex),
										(const char*)vertices + sizeof(float) * 3);

			device->EnableVertexAttribArray(positionAttribute(), true);
			device->EnableVertexAttribArray(colorAttribute(), true);

			static GLProgramUniform projectionViewMatrix("projectionViewMatrix");
			projectionViewMatrix(program);
			projectionViewMatrix.SetValue(Matrix4::Identity());

			device->DrawArrays(IGLDevice::TriangleFan, 0, 4);

			device->EnableVertexAttribArray(positionAttribute(), false);
			device->EnableVertexAttribArray(colorAttribute(), false);

			device->BlendFunc(IGLDevice::One, IGLDevice::OneMinusSrcAlpha, IGLDevice::Zero,
							  IGLDevice::One);
		}

		void GLRenderer::DrawImage(stmp::optional<client::IImage&> image,
								   const spades::Vector2& outTopLeft) {
			SPADES_MARK_FUNCTION();

			if (image == nullptr)
				SPRaise("Size must be specified when null image is provided");

			DrawImage(image,
					  AABB2(outTopLeft.x, outTopLeft.y, image->GetWidth(), image->GetHeight()),
					  AABB2(0, 0, image->GetWidth(), image->GetHeight()));
		}

		void GLRenderer::DrawImage(stmp::optional<client::IImage&> image,
								   const spades::AABB2& outRect) {
			SPADES_MARK_FUNCTION();

			DrawImage(image, outRect,
					  AABB2(0, 0, image ? image->GetWidth() : 0, image ? image->GetHeight() : 0));
		}

		void GLRenderer::DrawImage(stmp::optional<client::IImage&> image,
								   const spades::Vector2& outTopLeft, const spades::AABB2& inRect) {
			SPADES_MARK_FUNCTION();

			DrawImage(image,
					  AABB2(outTopLeft.x, outTopLeft.y, inRect.GetWidth(), inRect.GetHeight()),
					  inRect);
		}

		void GLRenderer::DrawImage(stmp::optional<client::IImage&> image,
								   const spades::AABB2& outRect, const spades::AABB2& inRect) {
			SPADES_MARK_FUNCTION();

			DrawImage(image, Vector2::Make(outRect.GetMinX(), outRect.GetMinY()),
					  Vector2::Make(outRect.GetMaxX(), outRect.GetMinY()),
					  Vector2::Make(outRect.GetMinX(), outRect.GetMaxY()), inRect);
		}

		void GLRenderer::DrawImage(stmp::optional<client::IImage&> image,
								   const spades::Vector2& outTopLeft,
								   const spades::Vector2& outTopRight,
								   const spades::Vector2& outBottomLeft,
								   const spades::AABB2& inRect) {
			SPADES_MARK_FUNCTION();

			EnsureSceneNotStarted();

			// d = a + (b - a) + (c - a)
			//	 = b + c - a
			Vector2 outBottomRight = outTopRight + outBottomLeft - outTopLeft;
			GLImage* img = dynamic_cast<GLImage*>(image.get_pointer());
			if (!img) {
				if (!image) {
					img = imageManager->GetWhiteImage();
				} else {
					// invalid type: not GLImage.
					SPInvalidArgument("image");
				}
			}

			imageRenderer->SetImage(img);

			Vector4 col = drawColorAlphaPremultiplied;
			if (legacyColorPremultiply) {
				// in legacy mode, image color is
				// non alpha-premultiplied.
				col.x *= col.w;
				col.y *= col.w;
				col.z *= col.w;
			}

			imageRenderer->Add(outTopLeft.x, outTopLeft.y, outTopRight.x, outTopRight.y,
							   outBottomRight.x, outBottomRight.y, outBottomLeft.x, outBottomLeft.y,
							   inRect.GetMinX(), inRect.GetMinY(), inRect.GetMaxX(),
							   inRect.GetMinY(), inRect.GetMaxX(), inRect.GetMaxY(),
							   inRect.GetMinX(), inRect.GetMaxY(), col.x, col.y, col.z, col.w);
		}

		void GLRenderer::DrawFilledTriangle(const Vector2& v0, const Vector2& v1, const Vector2& v2) {
			SPADES_MARK_FUNCTION();

			EnsureSceneNotStarted();

			imageRenderer->SetImage(imageManager->GetWhiteImage());

			Vector4 col = drawColorAlphaPremultiplied;
			if (legacyColorPremultiply) {
				col.x *= col.w;
				col.y *= col.w;
				col.z *= col.w;
			}

			imageRenderer->AddTriangle(v0.x, v0.y, v1.x, v1.y, v2.x, v2.y,
										col.x, col.y, col.z, col.w);
		}

		void GLRenderer::DrawShadedTriangle(const Vector2& v0, const Vector2& v1,
		                                    const Vector2& v2, const Vector4& c0,
		                                    const Vector4& c1, const Vector4& c2) {
			SPADES_MARK_FUNCTION();

			EnsureSceneNotStarted();

			imageRenderer->SetImage(imageManager->GetWhiteImage());
			imageRenderer->AddShadedTriangle(v0, v1, v2, c0, c1, c2);
		}

		void GLRenderer::DrawFilledRectFade(float x0, float y0, float x1, float y1,
                                    Vector4 color0, Vector4 color1, bool horizontal) {
			EnsureSceneNotStarted();
			if (color0.w <= 0.0F && color1.w <= 0.0F)
				return; // skip fully transparent draws
			imageRenderer->SetImage(imageManager->GetWhiteImage());
			imageRenderer->AddGradient(
				x0, y0, x1, y0, x1, y1, x0, y1,
				0.0F, 0.0F, 1.0F, 0.0F, 1.0F, 1.0F, 0.0F, 1.0F,
				color0.x, color0.y, color0.z, color0.w,
				color1.x, color1.y, color1.z, color1.w,
				horizontal
			);
		}

		void GLRenderer::DrawFlatGameMap(const spades::AABB2& outRect,
										 const spades::AABB2& inRect) {
			EnsureSceneNotStarted();
			if (flatMapRenderer)
				flatMapRenderer->Draw(outRect, inRect);
		}

		void GLRenderer::DrawFlatGameMap(const spades::Vector2& outTopLeft,
										 const spades::Vector2& outTopRight,
										 const spades::Vector2& outBottomLeft,
										 const spades::AABB2& inRect) {
			EnsureSceneNotStarted();
			if (flatMapRenderer)
				flatMapRenderer->Draw(outTopLeft, outTopRight, outBottomLeft, inRect);
		}

		void GLRenderer::BeginClippingCircle(const spades::Vector2& center, float radius) {
			SPADES_MARK_FUNCTION();

			EnsureSceneNotStarted();
			imageRenderer->Flush();

			device->Enable(IGLDevice::StencilTest, true);
			device->ClearStencil(0);
			device->Clear(IGLDevice::StencilBufferBit);

			// stamp a filled circle into the stencil buffer (value 1),
			// without touching the color buffer.
			device->ColorMask(false, false, false, false);
			device->StencilMask(0xFF);
			device->StencilFunc(IGLDevice::Always, 1, 0xFF);
			device->StencilOp(IGLDevice::Keep, IGLDevice::Keep, IGLDevice::Replace);

			SetColorAlphaPremultiplied(MakeVector4(1.0F, 1.0F, 1.0F, 1.0F));

			const int segments = Clamp((int)radius, 16, 64);
			Vector2 prev = center + MakeVector2(radius, 0.0F);
			for (int i = 1; i <= segments; i++) {
				const float ang = (float)i / (float)segments * kTwoPi;
				const auto& cur = center + MakeVector2(cosf(ang), sinf(ang)) * radius;
				DrawImage(nullptr, prev, cur, center, AABB2(0.0F, 0.0F, 1.0F, 1.0F));
				prev = cur;
			}

			imageRenderer->Flush();

			// subsequent draws now only show up where the stencil was stamped above.
			device->ColorMask(true, true, true, true);
			device->StencilFunc(IGLDevice::Equal, 1, 0xFF);
			device->StencilOp(IGLDevice::Keep, IGLDevice::Keep, IGLDevice::Keep);
		}

		void GLRenderer::EndClippingCircle() {
			SPADES_MARK_FUNCTION();

			EnsureSceneNotStarted();
			imageRenderer->Flush();

			device->Enable(IGLDevice::StencilTest, false);
		}

		void GLRenderer::BeginClippingRect(const spades::AABB2& outRect) {
			SPADES_MARK_FUNCTION();

			EnsureSceneNotStarted();
			imageRenderer->Flush();

			// `outRect` is in window units, the scissor box in framebuffer pixels
			// (bottom-up). Round outwards so the clip never eats a partial pixel.
			const float sx = static_cast<float>(device->ScreenWidth()) / ScreenWidth();
			const float sy = static_cast<float>(device->ScreenHeight()) / ScreenHeight();
			const int x0 = (int)floorf(outRect.GetMinX() * sx);
			const int x1 = (int)ceilf(outRect.GetMaxX() * sx);
			const int y0 = (int)floorf(outRect.GetMinY() * sy);
			const int y1 = (int)ceilf(outRect.GetMaxY() * sy);

			device->Enable(IGLDevice::ScissorTest, true);
			device->Scissor(x0, device->ScreenHeight() - y1, std::max(0, x1 - x0),
			                std::max(0, y1 - y0));
		}

		void GLRenderer::EndClippingRect() {
			SPADES_MARK_FUNCTION();

			EnsureSceneNotStarted();
			imageRenderer->Flush();

			device->Enable(IGLDevice::ScissorTest, false);
		}

		void GLRenderer::DrawModelOverlay(client::IModel& model,
		                                    const client::ModelOverlayParam& param) {
			SPADES_MARK_FUNCTION();
			
			// Only the optimized voxel model has an overlay pass.
			auto* glModel = dynamic_cast<GLOptimizedVoxelModel*>(&model);
			if (!glModel)
				return;

			EnsureInitialized();
			EnsureSceneNotStarted();

			// Everything queued so far has to end up underneath the model.
			imageRenderer->Flush();

			// The framebuffer is encoded by the hardware only in the sRGB 2D mode,
			// see `FrameDone`.
			const bool linearOutput =
				settings.r_srgb && settings.r_srgb2D && sceneUsedInThisFrame;

			// Only the scene uses the depth buffer and it is done with it by now, so it
			// is wiped to sort the model's own faces.
			device->Enable(IGLDevice::Blend, false);
			device->Enable(IGLDevice::DepthTest, true);
			device->Enable(IGLDevice::CullFace, true);
			device->DepthFunc(IGLDevice::Less);
			device->DepthMask(true);
			device->FrontFace(IGLDevice::CW);
			device->ClearDepth(1.0F);
			device->Clear(IGLDevice::DepthBufferBit);

			glModel->RenderOverlay(param, ScreenWidth(), ScreenHeight(), linearOutput);

			// Back to the state the 2D drawing expects.
			device->Enable(IGLDevice::DepthTest, false);
			device->Enable(IGLDevice::CullFace, false);
			device->Enable(IGLDevice::Blend, true);
			device->BlendFunc(IGLDevice::One, IGLDevice::OneMinusSrcAlpha, IGLDevice::Zero,
			                  IGLDevice::One);
		}

		void GLRenderer::SetColor(spades::Vector4 col) {
			drawColorAlphaPremultiplied = col;
			legacyColorPremultiply = true;
		}

		void GLRenderer::SetColorAlphaPremultiplied(spades::Vector4 col) {
			legacyColorPremultiply = false;
			drawColorAlphaPremultiplied = col;
		}

		void GLRenderer::FrameDone() {
			SPADES_MARK_FUNCTION();

			EnsureSceneNotStarted();
			imageRenderer->Flush();

			if (settings.r_debugTimingOutputScreen && settings.r_debugTiming) {
				GLProfiler::Context p(*profiler, "Draw GLProfiler Results");
				profiler->DrawResult();
				imageRenderer->Flush();
			}

			if (settings.r_srgb && settings.r_srgb2D && sceneUsedInThisFrame) {
				// copy buffer to WM given framebuffer
				float sw = ScreenWidth();
				float sh = ScreenHeight();

				device->Enable(IGLDevice::FramebufferSRGB, false);

				GLProfiler::Context p(*profiler, "Copying to WM-given Framebuffer");

				device->BindFramebuffer(IGLDevice::Framebuffer, 0);
				device->Enable(IGLDevice::Blend, false);
				device->Viewport(0, 0, device->ScreenWidth(), device->ScreenHeight());

				auto image = Handle<GLImage>::New(lastColorBufferTexture,
					device.GetPointerOrNull(), sw, sh, false);
				SetColorAlphaPremultiplied(MakeVector4(1, 1, 1, 1));
				DrawImage(*image, AABB2(0, sh, sw, -sh));
				imageRenderer->Flush(); // must flush now because handle is released soon
			}

			// ready for 2d draw of next frame
			Prepare2DRendering(true);

			profiler->EndFrame();

			++frameNumber;
		}

		void GLRenderer::Flip() {
			SPADES_MARK_FUNCTION();

			EnsureSceneNotStarted();

			device->Swap();

			UpdateRenderSize();
		}

		void GLRenderer::Prepare2DRendering(bool reset) {
			device->BlendFunc(IGLDevice::One, IGLDevice::OneMinusSrcAlpha, IGLDevice::Zero,
							  IGLDevice::One);
			device->Enable(IGLDevice::Blend, true);
			device->BindFramebuffer(IGLDevice::Framebuffer, 0);
			device->Viewport(0, 0, device->ScreenWidth(), device->ScreenHeight());
		}

		Handle<Bitmap> GLRenderer::ReadBitmap() {
			SPADES_MARK_FUNCTION();
			EnsureSceneNotStarted();
			auto bmp = Handle<Bitmap>::New(device->ScreenWidth(), device->ScreenHeight());
			device->ReadPixels(0, 0, device->ScreenWidth(), device->ScreenHeight(), IGLDevice::RGBA,
							   IGLDevice::UnsignedByte, bmp->GetPixels());
			return bmp;
		}

		void GLRenderer::GameMapChanged(int x, int y, int z, client::GameMap* map) {
			if (mapRenderer)
				mapRenderer->GameMapChanged(x, y, z, map);
			if (flatMapRenderer)
				flatMapRenderer->GameMapChanged(x, y, z, *map);
			if (mapShadowRenderer)
				mapShadowRenderer->GameMapChanged(x, y, z, map);
			if (waterRenderer)
				waterRenderer->GameMapChanged(x, y, z, map);
			if (mapOccupancy)
				mapOccupancy->GameMapChanged(x, y, z);
			if (ambientShadowRenderer)
				ambientShadowRenderer->GameMapChanged(x, y, z, map);
		}

		bool GLRenderer::BoxFrustrumCull(const AABB3& box) {
			if (renderingMirror) {
				// reflect
				AABB3 bx = box;
				std::swap(bx.min.z, bx.max.z);
				bx.min.z = 63.0F * 2.0F - bx.min.z;
				bx.max.z = 63.0F * 2.0F - bx.max.z;
				return PlaneCullTest(frustrum[0], bx) && PlaneCullTest(frustrum[1], bx) &&
					   PlaneCullTest(frustrum[2], bx) && PlaneCullTest(frustrum[3], bx) &&
					   PlaneCullTest(frustrum[4], bx) && PlaneCullTest(frustrum[5], bx);
			}

			return PlaneCullTest(frustrum[0], box) && PlaneCullTest(frustrum[1], box) &&
				   PlaneCullTest(frustrum[2], box) && PlaneCullTest(frustrum[3], box) &&
				   PlaneCullTest(frustrum[4], box) && PlaneCullTest(frustrum[5], box);
		}
		bool GLRenderer::SphereFrustrumCull(const Vector3& center, float radius) {
			if (renderingMirror) {
				// reflect
				Vector3 vx = center;
				vx.z = 63.0F * 2.0F - vx.z;

				for (int i = 0; i < 6; i++) {
					if (frustrum[i].GetDistanceTo(vx) < -radius)
						return false;
				}
				return true;
			}

			for (int i = 0; i < 6; i++) {
				if (frustrum[i].GetDistanceTo(center) < -radius)
					return false;
			}
			return true;
		}
	} // namespace draw
} // namespace spades