# Vulkan Renderer — TODO

Open work only; what is done is in the git history. The GL renderer in
`Sources/Draw/OpenGL/` defines the visual result, not how Vulkan gets there.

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

No temporary image is reused within a frame, so depth of field and bloom hold
many full-size targets. The lighting subsystems (map lighting, occupancy, ambient
shadow, radiosity, the shadow maps, SSAO) still set their images up in command
buffers of their own, submitted and waited for: at setup, not while drawing.

## Notes

- The lit map and model fragment shaders bind 16 sampled images with SSAO: exactly
  the per-stage minimum Vulkan guarantees. Anything more they sample must free one
  first (e.g. the four radiosity volumes packed into fewer images).
- Push constants: 128 bytes at most, see `VulkanPushConstants.h`.
