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
#include <vulkan/vulkan.h>
#include <Core/RefCountedObject.h>
#include <Core/Math.h>

namespace spades {
	namespace gui {
		class SDLVulkanDevice;
	}

	namespace draw {
		class VulkanSettings;
		class VulkanImage;

		class VulkanFramebufferManager {
		public:
			class BufferHandle {
				VulkanFramebufferManager *manager;
				size_t bufferIndex;
				bool valid;

			public:
				BufferHandle();
				BufferHandle(VulkanFramebufferManager *manager, size_t index);
				BufferHandle(const BufferHandle &);
				~BufferHandle();

				void operator=(const BufferHandle &);

				bool IsValid() const { return valid; }
				void Release();
				VkFramebuffer GetFramebuffer();
				Handle<VulkanImage> GetColorImage();
				Handle<VulkanImage> GetDepthImage();
				int GetWidth();
				int GetHeight();

				VulkanFramebufferManager *GetManager() { return manager; }
			};

		private:
			Handle<gui::SDLVulkanDevice> device;

			struct Buffer {
				VkFramebuffer framebuffer;
				Handle<VulkanImage> colorImage;
				Handle<VulkanImage> depthImage;
				int refCount;
				int w, h;
				VkFormat colorFormat;
			};

			bool useHighPrec;
			bool useHdr;
			bool useSRGB;

			bool doingPostProcessing;

			int renderWidth;
			int renderHeight;

			VkFormat fbColorFormat;
			VkFormat fbDepthFormat;

			// MSAA sample count for the scene attachments (1 = MSAA off). When > 1
			// the scene renders to multisampled colour/depth and is resolved into the
			// single-sample *Resolve images below before post-processing.
			VkSampleCountFlagBits sampleCount;
			bool useMSAA;

			// Main render framebuffer
			VkFramebuffer renderFramebuffer;
			Handle<VulkanImage> renderColorImage;
			Handle<VulkanImage> renderDepthImage;

			// The scene's depth and stencil as they are sampled: single-sample
			// colour images (`kSampledDepthFormat`, `kSampledStencilFormat`) that
			// VulkanDepthResolveFilter draws from the attachment, whatever its format
			// and sample count
			Handle<VulkanImage> sceneDepthSampleImage;
			Handle<VulkanImage> sceneStencilSampleImage;
			// The mirror's depth likewise, with SSAO or r_water 3
			Handle<VulkanImage> mirrorDepthSampleImage;

			// Single-sample resolve of the scene's colour. Only created when
			// useMSAA; the post-process chain and any code that *reads* the finished
			// scene samples it instead of the multisampled attachment. When MSAA is
			// off it stays null and GetResolvedColorImage() falls back to the render
			// image.
			Handle<VulkanImage> renderColorResolveImage;

			// Mirror framebuffer for water reflections
			VkFramebuffer mirrorFramebuffer;
			Handle<VulkanImage> mirrorColorImage;
			Handle<VulkanImage> mirrorDepthImage;

			// Single-sample resolve of the mirror's colour, so the water shader can
			// sample reflections under MSAA (the mirror attachments are multisampled
			// for pipeline compatibility with the scene). Only when useMSAA.
			Handle<VulkanImage> mirrorColorResolveImage;

			// Screen copy images for water refraction sampling
			// (can't sample from render targets during the water pass)
			Handle<VulkanImage> screenCopyColorImage;

			// Render pass used for all framebuffers
			VkRenderPass renderPass;
			// The scene pass continuing what is in its targets: colour, depth and
			// stencil loaded from where the scene's pass left them. Compatible with
			// renderPass, so every scene pipeline draws in it.
			VkRenderPass continueRenderPass;
			// The mirror's depth pre-pass, and its lit pass, clearing or continuing
			// that: the scene pass and its continue pass loading and storing only
			// what is read. Its stencil never is (the x-ray reveal is the main
			// view's), its depth after the lit pass only by the water's depth-aware
			// reflections (r_water 3).
			VkRenderPass mirrorPrepassRenderPass;
			VkRenderPass mirrorRenderPass;
			VkRenderPass mirrorContinueRenderPass;
			VkRenderPass spriteRenderPass; // Color-only render pass for soft sprite rendering
			VkFramebuffer spriteFramebuffer;

			std::vector<Buffer> buffers;

			void CreateRenderPass(bool mirrorDepthRead);

		public:
			/** The formats the depth and the stencil are sampled in, once drawn from
			 * the attachment by VulkanDepthResolveFilter */
			static constexpr VkFormat kSampledDepthFormat = VK_FORMAT_R32_SFLOAT;
			static constexpr VkFormat kSampledStencilFormat = VK_FORMAT_R8_UINT;

			/** Makes the targets, sized and formatted from the renderer's latched
			 * `settings` */
			VulkanFramebufferManager(Handle<gui::SDLVulkanDevice> device, VulkanSettings& settings,
			                         int renderWidth, int renderHeight);
			~VulkanFramebufferManager();

			/** Sets up for scene rendering. */
			void PrepareSceneRendering(VkCommandBuffer commandBuffer);

			BufferHandle PrepareForWaterRendering(VkCommandBuffer commandBuffer);
			BufferHandle StartPostProcessing();

			void MakeSureAllBuffersReleased();

			// Raw scene attachments (multisampled when useMSAA). Used as render-pass
			// attachments and for the scene-pass layout barriers — NOT for sampling.
			Handle<VulkanImage> GetDepthImage() { return renderDepthImage; }
			Handle<VulkanImage> GetColorImage() { return renderColorImage; }

			// Single-sample views of the finished scene for everything downstream
			// (post-process, water screen copy, framebuffer readback). The colour is
			// GetColorImage() itself when MSAA is off.
			Handle<VulkanImage> GetResolvedColorImage() {
				return useMSAA ? renderColorResolveImage : renderColorImage;
			}
			/** The scene's depth as a single-sample R32F image holding the raw depth,
			 * read in SHADER_READ_ONLY once VulkanDepthResolveFilter's Resolve drew it */
			Handle<VulkanImage> GetResolvedDepthImage() { return sceneDepthSampleImage; }
			/** The scene's stencil as a single-sample R8_UINT image, read in
			 * SHADER_READ_ONLY once VulkanDepthResolveFilter's ResolveStencil drew
			 * it. Holds the surface bits of VulkanSceneStencil.h once the scene is
			 * drawn. */
			Handle<VulkanImage> GetResolvedStencilImage() { return sceneStencilSampleImage; }
			bool IsMSAA() const { return useMSAA; }
			/** The mirror's depth sampled as the scene's (`GetResolvedDepthImage`),
			 * with SSAO or r_water 3: null otherwise */
			Handle<VulkanImage> GetMirrorResolvedDepthImage() { return mirrorDepthSampleImage; }
			VkSampleCountFlagBits GetSampleCount() const { return sampleCount; }

			// Resolves the multisampled scene colour into renderColorResolveImage
			// (single-sample), which the post-process chain then samples. No-op when
			// MSAA is off. Call once after all scene passes (main + water + sprites)
			// and before post-processing. `currentColorLayout` is the layout the
			// multisampled colour attachment is in at call time; the resolved image
			// is left in SHADER_READ_ONLY_OPTIMAL. Depth is drawn separately by
			// VulkanDepthResolveFilter.
			void ResolveScene(VkCommandBuffer commandBuffer, VkImageLayout currentColorLayout);

			VkFormat GetMainColorFormat() { return fbColorFormat; }
			VkRenderPass GetRenderPass() { return renderPass; }
			/** The scene pass continuing what is in its targets (`LOAD`): the
			 * water's, and the lit pass's after a depth pre-pass */
			VkRenderPass GetContinueRenderPass() { return continueRenderPass; }
			/** The mirror's depth pre-pass */
			VkRenderPass GetMirrorPrepassRenderPass() { return mirrorPrepassRenderPass; }
			/** The mirror's lit pass, after a depth pre-pass or not */
			VkRenderPass GetMirrorRenderPass(bool continuePrepass) {
				return continuePrepass ? mirrorContinueRenderPass : mirrorRenderPass;
			}
			VkRenderPass GetSpriteRenderPass() { return spriteRenderPass; }
			VkFramebuffer GetRenderFramebuffer() { return renderFramebuffer; }
			VkFramebuffer GetSpriteFramebuffer() { return spriteFramebuffer; }

			/**
			 * Creates BufferHandle with a given size and format.
			 */
			BufferHandle CreateBufferHandle(int w = -1, int h = -1, bool alpha = false);

			/**
			 * Creates BufferHandle with a given size and format.
			 */
			BufferHandle CreateBufferHandle(int w, int h, VkFormat colorFormat);

			Handle<VulkanImage> GetMirrorColorImage() { return mirrorColorImage; }
			Handle<VulkanImage> GetMirrorDepthImage() { return mirrorDepthImage; }
			VkFramebuffer GetMirrorFramebuffer() { return mirrorFramebuffer; }

			// Resolves the multisampled mirror colour into mirrorColorResolveImage
			// for the water shader (r_water >= 2). No-op when MSAA is off. Mirror
			// depth is resolved by the renderer via VulkanDepthResolveFilter.
			// `currentColorLayout` is the mirror colour's layout at call time; the
			// resolve target ends in SHADER_READ_ONLY_OPTIMAL.
			void ResolveMirrorColor(VkCommandBuffer commandBuffer, VkImageLayout currentColorLayout);

			void CopySceneForWaterSampling(VkCommandBuffer commandBuffer);

			// Single-sample images the water shader samples. The depth behind the
			// water is the scene's sampled depth, drawn before the water's pass.
			Handle<VulkanImage> GetWaterRefractionColorImage() { return screenCopyColorImage; }
			Handle<VulkanImage> GetWaterRefractionDepthImage() { return sceneDepthSampleImage; }
			// The mirror the water reflects, at r_water >= 2 only: null below.
			Handle<VulkanImage> GetWaterMirrorColorImage() {
				return mirrorColorResolveImage ? mirrorColorResolveImage : mirrorColorImage;
			}
			// r_water >= 3 only
			Handle<VulkanImage> GetWaterMirrorDepthImage() { return mirrorDepthSampleImage; }
		};
	} // namespace draw
} // namespace spades
