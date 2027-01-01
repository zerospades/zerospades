# Vulkan Renderer — TODO

Open work only; what is done is in the git history. The GL renderer in
`Sources/Draw/OpenGL/` defines the visual result, not how Vulkan gets there.

## Refused or left out rather than drawn

- [ ] **`D24_UNORM_S8_UINT` without multisampling** — the 1x path copies the depth
      aspect bit for bit into an R32F image (`CopyDepthForSampling`), which only reads
      as depth for `D32_SFLOAT_S8_UINT`. A GPU without that format is refused unless
      `r_multisamples` is on, whose resolve pass reads any format. A single-sample
      variant of that pass would serve it.
- [ ] **Models without a map** — `RenderModel` leaves them out, as the model
      pipelines bind the map's shadow textures and the cascades' sampling set. GL
      draws them. No screen of the game does that; a script could. Placeholder sets
      kept alive without a map, as `VulkanSceneLights::noOccupancy` is for the
      lights, would draw them.

## Renderer contract of the UI scale / high-DPI work

The 2D layer is in window units and the swapchain in pixels, as in GL: the
window is a high-DPI one, `ScreenPixelRatio()` is the swapchain's pixels per
window unit, clip rectangles are converted for the scissor, and both sizes are
re-read whenever the swapchain is made again. What is left of that contract:

- [ ] **`CreateImageWithoutMipmaps`**, once `IRenderer` has it: an image created
      with `mipLevels = 1` (the 6x8 pixel font's enlarged atlases); the default
      falls back to `CreateImage`, whose mip chain blurs that font at fractional
      scales.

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
`VulkanProgram`, `VulkanShader`, `VulkanProgramManager` and `VulkanPipeline` serve
the water renderer alone, every other renderer building its pipelines by hand;
`VulkanPipeline` assumes one colour attachment and a fixed viewport unless dynamic.

## Notes

- The lit map and model fragment shaders bind 16 sampled images with SSAO: exactly
  the per-stage minimum Vulkan guarantees. Anything more they sample must free one
  first (e.g. the four radiosity volumes packed into fewer images).
- Push constants: 128 bytes at most, see `VulkanPushConstants.h`.
