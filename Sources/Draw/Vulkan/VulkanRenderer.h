/*
 Copyright (c) 2013 Fran6nd

 This file is part of ZeroSpades, a fork of OpenSpades.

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

#include <memory>
#include <vector>
#include <string>
#include <unordered_map>
#include <vulkan/vulkan.h>

#include <Client/IGameMapListener.h>
#include <Client/IRenderer.h>
#include <Client/SceneDefinition.h>
#include <Core/Math.h>

#include "VulkanDynamicLight.h"
#include "VulkanSceneLights.h"
#include "VulkanSceneView.h"
#include "VulkanSettings.h"

namespace spades {
	namespace gui {
		class SDLVulkanDevice;
	}

	namespace draw {
		class VulkanMapRenderer;
		class VulkanModelRenderer;
		class VulkanSpriteRenderer;
		class VulkanLongSpriteRenderer;
		class VulkanGlareRenderer;
		class VulkanModelOverlayRenderer;
		class VulkanScreenSpaceAmbientOcclusion;
		class VulkanMapOccupancy;
		class VulkanImageRenderer;
		class VulkanWaterRenderer;
		class VulkanFlatMapRenderer;
		class VulkanShadowMapRenderer;
		class VulkanMapShadowRenderer;
		class VulkanFramebufferManager;
		class VulkanProgramManager;
		class VulkanModelManager;
		class VulkanImageManager;
		class VulkanPipelineCache;
		class VulkanProgram;
		class VulkanShader;
		class VulkanImage;
		class VulkanTemporaryImagePool;
		class VulkanBuffer;
		class VulkanAutoExposureFilter;
		class VulkanBloomFilter;
		class VulkanFogFilter;
		class VulkanDepthOfFieldFilter;
		class VulkanFXAAFilter;
		class VulkanTemporalAAFilter;
		class VulkanCameraBlurFilter;
		class VulkanResampleBicubicFilter;
		class VulkanCavityOutlineFilter;
		class VulkanDepthResolveFilter;
		class VulkanColorCorrectionFilter;
		class VulkanLensFlareFilter;
		class VulkanAmbientShadowRenderer;
		class VulkanRadiosityRenderer;

		class VulkanRenderer : public client::IRenderer, public client::IGameMapListener {
			struct DebugLine {
				Vector3 v1, v2;
				Vector4 color;
			};

			// Deferred deletion queue entry
			struct DeferredDeletion {
				Handle<RefCountedObject> object;
				// The frame slots whose fences have yet to be waited on before
				// nothing submitted can still use the object, a bit each
				uint32_t pendingSlots;
			};

			// Pending texture upload (staged, not yet submitted)
			struct PendingUpload {
				VkCommandBuffer commandBuffer;
				Handle<VulkanBuffer> stagingBuffer;
			};

			// First, so that everything built from a latched setting sees one value
			VulkanSettings settings;
			Handle<gui::SDLVulkanDevice> device;
			client::GameMap* map;
			bool inited;
			bool sceneUsedInThisFrame;

			client::SceneDefinition sceneDef;

			std::vector<DebugLine> debugLines;
			std::vector<VulkanDynamicLight> lights;

			// Vulkan rendering resources
			std::vector<VkCommandBuffer> commandBuffers;
			/** Per swapchain image, what a frame records once its 2D layer is
			 * drawn: the scene onto the swapchain image, then the 2D layer */
			std::vector<VkCommandBuffer> presentCommandBuffers;
			VkRenderPass renderPass;
			// Variant of renderPass for 2D-only frames (no scene blit): clears the
			// swapchain colour from an UNDEFINED initial layout instead of LOADing it
			// from COLOR_ATTACHMENT_OPTIMAL. Render-pass-compatible with renderPass,
			// so the same swapchainFramebuffers are reused.
			VkRenderPass renderPass2D = VK_NULL_HANDLE;
			std::vector<VkFramebuffer> swapchainFramebuffers;

			// Frame synchronization
			uint32_t currentImageIndex;
			uint32_t currentFrameSlot; // cycles 0..maxFramesInFlight-1, matches semaphore slots
			VkSemaphore imageAvailableSemaphore;
			VkSemaphore renderFinishedSemaphore;
			std::vector<VkFence> inFlightFences; // sized to maxFramesInFlight, not image count
			// One entry per swapchain image: the in-flight-slot fence of the frame
			// that last rendered to that image (VK_NULL_HANDLE if none). Because the
			// swapchain has more images than frame slots, and per-image resources
			// (command buffer, descriptor pools, vertex buffers) are reused by image
			// index, we must wait on the previous user of an image before recording
			// into it again — otherwise (notably under MAILBOX on AMD) we reset/
			// overwrite resources the GPU is still reading. Not a Handle/owned fence,
			// just a reference into inFlightFences.
			std::vector<VkFence> imagesInFlight;

			// Deferred deletion queue for buffers that may still be in use by GPU
			std::vector<DeferredDeletion> deferredDeletions;
			std::vector<PendingUpload> pendingUploads;

			float fogDistance;
			Vector3 fogColor;

			Matrix4 projectionMatrix;
			Matrix4 viewMatrix;
			Matrix4 projectionViewMatrix;

			Plane3 frustrum[6];

			Vector4 drawColorAlphaPremultiplied;
			bool legacyColorPremultiply;

			unsigned int lastTime;
			float lastDt{0.0f};
			std::uint32_t frameNumber = 0;
			uint32_t lastSwapchainGeneration{0};

			// Counts consecutive per-frame queue-submit failures so a persistent
			// failure surfaces as an error instead of spamming the log every frame.
			int consecutiveSubmitFailures{0};

			bool duringSceneRendering;
			bool renderingMirror;

			std::unique_ptr<VulkanMapRenderer> mapRenderer;
			std::unique_ptr<VulkanModelRenderer> modelRenderer;
			std::unique_ptr<VulkanSpriteRenderer> spriteRenderer;
			std::unique_ptr<VulkanLongSpriteRenderer> longSpriteRenderer;
			std::unique_ptr<VulkanGlareRenderer> glareRenderer;
			/** Made on the first DrawModelOverlay */
			std::unique_ptr<VulkanModelOverlayRenderer> modelOverlayRenderer;
			std::unique_ptr<VulkanImageRenderer> imageRenderer;
			std::unique_ptr<VulkanWaterRenderer> waterRenderer;
			std::unique_ptr<VulkanFlatMapRenderer> flatMapRenderer;
			std::unique_ptr<VulkanShadowMapRenderer> shadowMapRenderer;
			std::unique_ptr<VulkanMapShadowRenderer> mapShadowRenderer;
			std::unique_ptr<VulkanAmbientShadowRenderer> ambientShadowRenderer;
			// The map's clearance, which hides the dynamic lights behind it
			std::unique_ptr<VulkanMapOccupancy> mapOccupancy;
			std::unique_ptr<VulkanRadiosityRenderer> radiosityRenderer;
			std::unique_ptr<VulkanFramebufferManager> framebufferManager;
			Handle<VulkanProgramManager> programManager;
			Handle<VulkanModelManager> modelManager;
			std::unique_ptr<VulkanImageManager> imageManager;
			Handle<VulkanPipelineCache> pipelineCache;
			Handle<VulkanTemporaryImagePool> temporaryImagePool;
		std::unique_ptr<VulkanAutoExposureFilter> autoExposureFilter;
		std::unique_ptr<VulkanBloomFilter> bloomFilter;
		std::unique_ptr<VulkanFogFilter> fogFilter;
		std::unique_ptr<VulkanDepthOfFieldFilter> depthOfFieldFilter;
		std::unique_ptr<VulkanFXAAFilter> fxaaFilter;
		std::unique_ptr<VulkanTemporalAAFilter> temporalAAFilter;
		std::unique_ptr<VulkanCameraBlurFilter> cameraBlurFilter;
		std::unique_ptr<VulkanResampleBicubicFilter> resampleBicubicFilter;
		std::unique_ptr<VulkanCavityOutlineFilter> cavityOutlineFilter;
		std::unique_ptr<VulkanColorCorrectionFilter> colorCorrectionFilter;
		std::unique_ptr<VulkanLensFlareFilter> lensFlareFilter;
		// MSAA only: resolves the multisampled scene depth into the single-sample
		// R32F resolved-depth image that soft sprites, water and the depth-reading
		// post filters sample. Null when MSAA is off.
		std::unique_ptr<VulkanDepthResolveFilter> depthResolveFilter;
			/** Screen-space ambient occlusion (`r_ssao`), with the render targets */
			std::unique_ptr<VulkanScreenSpaceAmbientOcclusion> ambientOcclusion;

			Handle<VulkanImage> whiteImage; // 1x1 white image for solid color rendering

			// The frame's dynamic lights as the lit shaders read them
			std::unique_ptr<VulkanSceneLights> sceneLights;
			// How the scene's passes see the world, the same for every draw of a pass
			std::unique_ptr<VulkanSceneView> sceneView;

			// Sky gradient rendering
			VkPipeline skyPipeline;
			VkPipelineLayout skyPipelineLayout;
			Handle<VulkanBuffer> skyVertexBuffer;
			Handle<VulkanBuffer> skyIndexBuffer;

			// MultiplyScreenColor pipeline (fullscreen multiplicative tint)
			VkPipeline multiplyColorPipeline;
			VkPipelineLayout multiplyColorPipelineLayout;
			std::vector<Vector3> pendingMultiplyColors;

			int renderWidth;
			int renderHeight;

			void BuildProjectionMatrix();
			void BuildView();
			void BuildFrustrum();
			bool OutlinesWanted() const;
			/** Whether water of at least quality `level` (`r_water`) is drawn */
			bool WaterWanted(int level);

			void EnsureInitialized();
			void EnsureSceneStarted();
			void EnsureSceneNotStarted();

			void InitializeVulkanResources();
			void CreateRenderPass();
			void CreateFramebuffers();
			void CreateCommandBuffers();
			void CleanupVulkanResources();
			void RecreateSwapchainDependencies();

			/** The render size the window and `r_scale` ask for now */
			VkExtent2D DesiredRenderExtent() const;

			/** Rebuilds what is sized to the render size, at the size asked for:
			 * between frames, with the device idle */
			void RecreateRenderTargets();

			/**
			 * Begins a frame on the swapchain: brings it, and what the renderer
			 * sizes from it, in line with the window, then acquires an image.
			 * Returns UINT32_MAX when the frame cannot be drawn: the window is
			 * minimised, or the swapchain went out of date; it is then dropped,
			 * and a minimised window waits about a frame rather than spin.
			 */
			uint32_t AcquireFrameImage();

			/** Sets the viewport and scissor every pass drawing into the scene's
			 * targets uses: the render size, flipped so the scene comes out the way
			 * up GL's does */
			void SetSceneViewport(VkCommandBuffer commandBuffer) const;

			/** Whether the scene's views start with a depth pre-pass, as GL's: of the
			 * map at `r_depthPrepass`, of the models too for SSAO, which reads the
			 * depth of everything opaque before anything is lit */
			bool UsesDepthPrepass() const;
			bool UsesFullDepthPrepass() const;

			/** Makes the screen-space ambient occlusion for the render targets, if
			 * `r_ssao` asks for it, and points the scene views at it: with the
			 * device idle */
			void ConfigureAmbientOcclusion();

			/** Records `view`'s ambient occlusion from its depth pre-pass, between the
			 * pre-pass and the lit pass, leaving the depth an attachment again */
			void RenderAmbientOcclusion(VkCommandBuffer commandBuffer, VulkanSceneView::View view);

			/**
			 * Records the depth pre-pass of the view being drawn into `framebuffer`:
			 * the scene pass, clearing to `clearValues`, writing the depth of the map
			 * (and the models' with `withModels`) and nothing else. The lit pass
			 * then continues it (`GetContinueRenderPass`), meeting that depth.
			 */
			void RecordDepthPrepass(VkCommandBuffer commandBuffer, VkFramebuffer framebuffer,
			                        const VkClearValue (&clearValues)[2], bool withModels);

			/** Whether this frame already found the swapchain unusable, so that
			 * its 2D pass does not try (and wait) again */
			bool frameImageUnavailable{false};

			/** The scene under way is drawn for EndSceneToBitmap: into the scene's
			 * targets and through its filters only, never onto the swapchain image */
			bool sceneToBitmap{false};

			/** A frame spent on EndSceneToBitmap left its swapchain image acquired
			 * and unpresented, its acquire semaphore still to be waited on: the
			 * frame that follows draws into that image instead of acquiring one */
			bool frameImageHeld{false};

			/** What the scene of this frame left to bring onto the swapchain image,
			 * and the filter to scale it with */
			Handle<VulkanImage> presentBlitSource;
			VkFilter presentBlitFilter{VK_FILTER_LINEAR};

			/** This frame is already on screen: ReadBitmap presented it */
			bool framePresented{false};

			/** The filtered scene of the frame's last submission, read back from its
			 * colour target once that submission is done */
			Handle<Bitmap> ReadSceneColor();

			uint32_t FindMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags properties);
			uint32_t FindMemoryTypeWithFallback(uint32_t typeFilter,
			                                    VkMemoryPropertyFlags preferred,
			                                    VkMemoryPropertyFlags fallback);

			void RecordCommandBuffer(uint32_t imageIndex);
			/** Records the scene's blit onto the swapchain image and the 2D layer
			 * over it, and, given a buffer, copies the finished image into it */
			void RecordPresentCommandBuffer(uint32_t imageIndex, VkBuffer readback);
			/** Submits what is left of the frame and presents it. Given a buffer,
			 * waits for the frame and leaves the swapchain image's pixels in it.
			 * False when there was no image to draw into. */
			bool PresentFrame(VkBuffer readback);
			void Record2DCommandBuffer(uint32_t imageIndex);

			// Sky gradient rendering
			void CreateSkyPipeline();
			void DestroySkyPipeline();
			void RenderSky(VkCommandBuffer commandBuffer);

			// MultiplyScreenColor rendering
			void CreateMultiplyColorPipeline();
			void DestroyMultiplyColorPipeline();
			void RenderMultiplyColors(VkCommandBuffer commandBuffer);

			// Debug line rendering
			VkPipeline debugLinePipeline;
			VkPipelineLayout debugLinePipelineLayout;
			void CreateDebugLinePipeline();
			void DestroyDebugLinePipeline();
			void RenderDebugLines(VkCommandBuffer commandBuffer);

			/** Draws every model flagged `xray` again where the world hides it, in the
			 * colour the model asked for. The world marks the stencil buffer as it is
			 * drawn, which is what tells this pass where "behind the world" is. Must be
			 * called inside a render pass that still has the scene's colour and
			 * depth+stencil attached, and before the model list is cleared. */
			void RenderXRayPass(VkCommandBuffer commandBuffer);

			// Deferred deletion queue management
			void ProcessDeferredDeletions();
			/** Gives the current frame slot a signalled fence again, after a
			 * submission that was to signal it failed. */
			void RestoreFrameFence();
			void FlushPendingUploads();

			// Handles the result of a per-frame queue submit. Logs the first
			// failure, and after several consecutive failures raises an error so
			// the user sees a dialog rather than an endless silent log loop.
			// Resets on the first success.
			void HandleSubmitResult(VkResult result, const char* where);

			// Waits for the previous frame that rendered to currentImageIndex (if any)
			// and records the current slot's fence as that image's in-flight fence.
			// Call right after acquiring, before re-recording per-image resources.
			void WaitForImageInFlight();

		protected:
			~VulkanRenderer();

		public:
			/**
			 * The front of the depth range the first-person view's models are drawn
			 * into (`ModelRenderParam::depthHack`), so that they stay in front of the
			 * world. The world only reaches it within a hair of the near plane.
			 */
			static constexpr float kFirstPersonDepthEnd = 0.1F;

			VulkanRenderer(Handle<gui::SDLVulkanDevice> device);

			bool BoxFrustrumCull(const AABB3& box);
			bool SphereFrustrumCull(const Vector3& center, float radius);

			// IRenderer implementation
			void Init() override;
			void Shutdown() override;

			Handle<client::IImage> RegisterImage(const char* filename) override;
			Handle<client::IModel> RegisterModel(const char* filename) override;

			Handle<client::IImage> CreateImage(Bitmap& bitmap) override;
			Handle<client::IModel> CreateModel(VoxelModel& model) override;

			void SetGameMap(stmp::optional<client::GameMap&>) override;

			void SetFogDistance(float) override;
			void SetFogColor(Vector3) override;

			/** The factor the world's lighting but the sun's, the fog and the sky are
			 * drawn with, in `[0, 1]`. */
			float GetDaylight() const { return sceneDef.daylight; }

			/** The factor the sun's light is drawn with. At `0` the sun casts no light
			 * and no shadow. */
			float GetSunlight() const { return sceneDef.sunlight; }

			/** The Fog Colour as set: the colour of the fog and the sky in full daylight. */
			Vector3 GetFullDaylightFogColor() const { return fogColor; }

			/** The colour the fog and the sky are drawn in: the Fog Colour times the
			 * daylight. */
			Vector3 GetFogColor() const { return fogColor * GetDaylight(); }

			/** The colour solid geometry fades to with distance: none when a fog filter
			 * draws the fog over it afterwards. */
			Vector3 GetFogColorForSolidPass();

			/** `GetFogColorForSolidPass` in full daylight: the sky's light, which the
			 * lighting shaders scale by the daylight themselves. */
			Vector3 GetFullDaylightFogColorForSolidPass();

			/** The sun's and the sky's light of the frame, as the lit shaders take it. */
			VulkanSceneLights::SunSky GetSunSky();

			/** How the pass under way sees the world, as `VulkanSceneView` holds it */
			VulkanSceneView::Parameters GetSceneViewParameters();

			float GetFogDistance() { return fogDistance; }

			const client::SceneDefinition& GetSceneDef() const { return sceneDef; }
			const std::vector<VulkanDynamicLight>& GetDynamicLights() const { return lights; }

			// Canonical sun direction (points TOWARD the sun), matching the lens
			// flare, water and lit shaders. Single source of truth so the shadow
			// projection is derived from the sun rather than a duplicated constant.
			Vector3 GetSunDirection() const { return MakeVector3(0.0F, -1.0F, -1.0F).Normalize(); }

			const Matrix4& GetProjectionViewMatrix() const { return projectionViewMatrix; }
			const Matrix4& GetViewMatrix() const { return viewMatrix; }
			const Matrix4& GetProjectionMatrix() const { return projectionMatrix; }
			VulkanImage* GetWhiteImage() { return whiteImage.GetPointerOrNull(); }

			/** Binds the view the pass under way sees the world through, the main one or
			 * the water's mirrored one, as set `VulkanSceneView::Set` of `layout`. */
			void BindSceneView(VkCommandBuffer, VkPipelineLayout layout);

			/** The layout of the set `BindSceneView` binds */
			VkDescriptorSetLayout GetSceneViewSetLayout() const;

			/** The frame's dynamic lights, which the lit pipelines bind as set 2 */
			VulkanSceneLights& GetSceneLights() { return *sceneLights; }
			bool IsRenderingMirror() const { return renderingMirror; }
			/** The size the scene is drawn and post-processed at: the window's,
			 * scaled by `r_scale` as GL does. The final blit scales it to the
			 * swapchain, by `r_scaleFilter`. The 2D layer and `ScreenWidth` /
			 * `ScreenHeight` stay in the window's units. */
			int GetRenderWidth() const { return renderWidth; }

			/** The settings latched for the renderer's life (`VulkanSettings`) */
			VulkanSettings& GetSettings() { return settings; }
			int GetRenderHeight() const { return renderHeight; }

			void StartScene(const client::SceneDefinition& def) override;

			void AddDebugLine(Vector3 a, Vector3 b, Vector4 color) override;

			void AddSprite(client::IImage&, Vector3 center, float radius, float rotation) override;
			void AddLongSprite(client::IImage&, Vector3 p1, Vector3 p2, float radius) override;
			void AddImagePlane(client::IImage&, Vector3 origin, Vector3 axisU,
			                   Vector3 axisV) override;
			void AddGlare(client::IImage&, const client::GlareParam&) override;

			void AddLight(const client::DynamicLightParam& light) override;

			void RenderModel(client::IModel&, const client::ModelRenderParam& param) override;

			void EndScene() override;
			Handle<Bitmap> EndSceneToBitmap() override;

			void MultiplyScreenColor(Vector3) override;

			void SetColor(Vector4) override;
			void SetColorAlphaPremultiplied(Vector4) override;

			void DrawImage(stmp::optional<client::IImage&>, const Vector2& outTopLeft) override;
			void DrawImage(stmp::optional<client::IImage&>, const AABB2& outRect) override;
			void DrawImage(stmp::optional<client::IImage&>, const Vector2& outTopLeft, const AABB2& inRect) override;
			void DrawImage(stmp::optional<client::IImage&>, const AABB2& outRect, const AABB2& inRect) override;
			void DrawImage(stmp::optional<client::IImage&>, const Vector2& outTopLeft, const Vector2& outTopRight,
			               const Vector2& outBottomLeft, const AABB2& inRect) override;

			void DrawFilledTriangle(const Vector2& v0, const Vector2& v1, const Vector2& v2) override;
			void DrawShadedTriangle(const Vector2& v0, const Vector2& v1, const Vector2& v2,
			                        const Vector4& c0, const Vector4& c1,
			                        const Vector4& c2) override;
			void DrawFilledRectFade(float x0, float y0, float x1, float y1, Vector4 color0,
			                        Vector4 color1, bool horizontal) override;

			void DrawFlatGameMap(const AABB2& outRect, const AABB2& inRect) override;
			void DrawModelOverlay(client::IModel&, const client::ModelOverlayParam&) override;
			void DrawFlatGameMap(const Vector2& outTopLeft, const Vector2& outTopRight,
			                     const Vector2& outBottomLeft, const AABB2& inRect) override;

			void BeginClippingCircle(const Vector2& center, float radius) override;
			void EndClippingCircle() override;
			void BeginClippingRect(const AABB2& outRect) override;
			void EndClippingRect() override;

			void FrameDone() override;
			void Flip() override;

			Handle<Bitmap> ReadBitmap() override;

			float ScreenWidth() override;
			float ScreenHeight() override;
			float ScreenPixelRatio() override;

			client::RendererInfo GetRendererInfo() override;

			// IGameMapListener implementation
			void GameMapChanged(int x, int y, int z, client::GameMap*) override;

			// Vulkan-specific methods
			VulkanMapRenderer* GetMapRenderer() { return mapRenderer.get(); }
			VulkanModelRenderer* GetModelRenderer() { return modelRenderer.get(); }
			VulkanSpriteRenderer* GetSpriteRenderer() { return spriteRenderer.get(); }
			VulkanWaterRenderer* GetWaterRenderer() { return waterRenderer.get(); }
			VulkanShadowMapRenderer* GetShadowMapRenderer() { return shadowMapRenderer.get(); }
			VulkanMapShadowRenderer* GetMapShadowRenderer() { return mapShadowRenderer.get(); }
			VulkanAmbientShadowRenderer* GetAmbientShadowRenderer() { return ambientShadowRenderer.get(); }
			VulkanRadiosityRenderer* GetRadiosityRenderer() { return radiosityRenderer.get(); }
			VulkanFramebufferManager* GetFramebufferManager() { return framebufferManager.get(); }
			VkPipelineCache GetPipelineCache() const;

		// Program registration API
		VulkanProgram* RegisterProgram(const std::string& name);
		VulkanShader* RegisterShader(const std::string& name);
			Handle<gui::SDLVulkanDevice> GetDevice() { return device; }
			VkRenderPass GetRenderPass() const { return renderPass; } // Swapchain render pass (for UI)
			VkRenderPass GetOffscreenRenderPass() const; // Offscreen render pass (for 3D)
			uint32_t GetCurrentFrameIndex() const { return currentFrameSlot; }
			// Monotonic frame counter (incremented each FrameDone). Lets per-frame
			// resources distinguish multiple uses within one frame from frame-to-frame
			// reuse of the same in-flight slot.
			std::uint32_t GetFrameNumber() const { return frameNumber; }

			// Queue a buffer for deferred deletion (will be deleted after GPU is done with it)
			void QueueBufferForDeletion(Handle<VulkanBuffer> buffer);
			/** Keeps `object` alive until no frame in flight can still be using it. */
			void QueueForDeletion(Handle<RefCountedObject> object);

			// Temporary image pool for render target reuse
			VulkanTemporaryImagePool* GetTemporaryImagePool() { return temporaryImagePool.GetPointerOrNull(); }
		};

	} // namespace draw
} // namespace spades
