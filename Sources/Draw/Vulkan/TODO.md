# Vulkan Renderer — TODO

Open work only; what is done is in the git history. The GL renderer in
`Sources/Draw/OpenGL/` defines the visual result, not how Vulkan gets there.

## Wrong results

- [ ] **Depth copies wrong under `D24_UNORM_S8_UINT`** — the 1x path copies the depth
      aspect bit for bit into an R32F image (`CopyDepthForSampling`), which only reads
      as depth for `D32_SFLOAT_S8_UINT`. A GPU without that format falls back to D24,
      whose packed 24-bit integers then read as garbage floats. Convert in a fragment
      or compute pass there, or refuse Vulkan in setup without D32S8.

- [ ] **Lit models without a map** — the model pipelines take a set without
      bindings as set 1 when there is no shadow map renderer, yet every lit model
      shader reads `ShadowSampling` and the cascades there, and `DrawInstances`
      binds sets 0 and 1 only with a map. A scene that draws a model before a map
      is set makes an invalid pipeline. Keep placeholder sets alive without a map,
      as `VulkanSceneLights::noOccupancy` does for the lights.

## Unchecked device support

- [ ] **Optional formats have no fallback** — `R32G32_SFLOAT` filtered (ambient
      shadows), `A2R10G10B10_UNORM` (radiosity), `D32_SFLOAT` depth (cascades,
      model previews) and 512-texel 3D images are only reported in the log at
      device setup (`SDLVulkanDevice::ResolveSampleCount`). Fall back
      (`R16G16_SFLOAT`, `A2B10G10R10` with a swizzled encode) or refuse Vulkan.
- [ ] **A swapchain remade in another format** — the 2D render passes and
      pipelines are built once from the first swapchain's format and not rebuilt
      should a recreated swapchain pick another.
- [ ] **Pipeline cache payload** — only the header is validated; a file cut short
      while being written keeps a valid header. Write to a temporary file and
      rename, with a length and checksum beside the blob.

## Renderer contract of the UI scale / high-DPI work

The 2D layer is in window units and the swapchain in pixels, as in GL: the
window is a high-DPI one, `ScreenPixelRatio()` is the swapchain's pixels per
window unit, clip rectangles are converted for the scissor, and both sizes are
re-read whenever the swapchain is made again. What is left of that contract:

- [ ] **`CreateImageWithoutMipmaps`**, once `IRenderer` has it: an image created
      with `mipLevels = 1` (the 6x8 pixel font's enlarged atlases); the default
      falls back to `CreateImage`, whose mip chain blurs that font at fractional
      scales.
- [ ] **Screenshots hold the scene only** — `ReadBitmap` reads the scene's
      resolved colour image, so a screenshot leaves out the 2D layer GL's
      includes (the model editor's bars, the HUD).

## Unscheduled ideas

Pipeline derivatives for the three water programs; merging compatible render
passes into subpasses; more transient targets through `VulkanTemporaryImagePool`;
indirect drawing, instancing and GPU culling for the map; async uploads on a
transfer queue; resolving the mirror's multisampled depth at `r_water` 3 through
`VK_KHR_depth_stencil_resolve` instead of storing it whole for a resolve pass.

Framebuffers and descriptor sets are made anew every frame by each post-process
filter and by the 2D layer's `Flush` (vertex and index buffers too): cache them
per (render pass, image view) and keep grow-only buffers. Static geometry (chunks,
models, water) sits in host-visible memory: stage it to device-local memory.
`VulkanImageWrapper::Update` and the one-time uploads stall the queue
(`vkQueueWaitIdle`), once per dirty minimap chunk. No temporary image is reused
within a frame, so depth of field and bloom hold many full-size targets.
`VulkanDescriptorPool`, `VulkanPipelineBuilder`, the base members of
`VulkanPostProcessFilter` and `SDLVulkanDevice`'s own fences are unused;
`VulkanPipeline` assumes one colour attachment and a fixed viewport unless dynamic.

## Notes

- The lit map and model fragment shaders bind 16 sampled images with SSAO: exactly
  the per-stage minimum Vulkan guarantees. Anything more they sample must free one
  first (e.g. the four radiosity volumes packed into fewer images).
- Push constants: 128 bytes at most, see `VulkanPushConstants.h`.
