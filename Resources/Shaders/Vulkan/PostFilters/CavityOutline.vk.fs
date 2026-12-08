/*
 Copyright (c) 2026 Fran6nd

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

// Screen-space cavity / silhouette outline.
//
// For every pixel we sample the depth buffer at the centre and four
// cardinal neighbours, linearise each value to view-space distance,
// and run a 5-tap discrete Laplacian:
//
//     L = | 4·zC − (zR + zL + zU + zD) |
//
// On a smooth surface (flat OR slanted), each pair of opposite
// neighbours averages to zC, so L collapses to ~0. At a silhouette
// the centre lies on one side of a depth jump and L spikes to the
// jump magnitude. We normalise L by zC (relative threshold) so a
// 5 cm step at 1 m and a 5 m step at 100 m count the same, and feed
// the ratio through a smoothstep gate to produce the edge alpha.
//
// We deliberately do NOT reconstruct world position here. Inverse
// projection blows up near the far plane: at a silhouette where one
// neighbour is sky (z ≈ 1.0), the reconstructed world position
// approaches infinity, dominates the tangent baseline, and crushes
// the edge ratio to zero. Linearised depth + Laplacian sidesteps the
// problem entirely and is cheap.
//
// Distance fade uses the centre tap's linear depth against
// `fogDistance`, so the filter does not depend on the fog filter.
//
// An edge belongs to the surface on its near side (the nearest tap), and is
// left out where that surface draws no outline: the scene's stencil carries
// that per pixel (kStencilBitNoOutline, VulkanSceneStencil.h), stamped by a
// model drawn without `drawOutline` or a ghost, which GL draws no outline for.

#version 450
#extension GL_GOOGLE_include_directive : require

// The scene's outlines: black where the depth jumps, drawn over the opaque
// scene in a colour-only pass of its own before the water, the ghosts' colour
// aside, and every sprite, as GL draws its outlines with the opaque scene.
// Blended as (0, 0, 0, alpha) with ONE_MINUS_SRC_ALPHA, so the scene goes
// towards black by alpha. Nothing at or below the water's surface is outlined.

layout(location = 0) out vec4 fragColor;

layout(set = 0, binding = 0) uniform sampler2D depthTexture;
layout(set = 0, binding = 1) uniform usampler2D stencilTexture;
// The waves' heights (VulkanWaterRenderer's), read under r_water 2 and 3 only
layout(set = 0, binding = 2) uniform sampler2DArray waveTextureArray;

#include "../WaterSurface.glsl"

// kStencilBitNoOutline in VulkanSceneStencil.h
const uint kStencilBitNoOutline = 2u;

// Map z of the water's surface at rest, and of the top of the map's bottom
// layer under it: what lies at the surface or deeper (z grows downwards) is not
// outlined. Where waves move the surface, the cut follows them.
const float kWaterSurfaceZ = 63.0;
const float kWaterSurfaceEpsilon = 0.05;

layout(push_constant) uniform Params {
    vec4 invViewport;          // xy = 1/size, z = 1 in a parallel projection, w = 1 to spare the water
    vec4 zNearFarFogStrength;  // x = zNear, y = zFar, z = fogDistance, w = strength
    vec4 thresholds;           // x = relative threshold (fraction of the nearest depth),
                               // y = the water's waves: 2 or 3 as r_water, else none
    // The inverse of the scene's projection-view, for a point of the view
    // ray through NDC (x, y): x * rayX + y * rayY + rayW, homogeneous
    vec4 rayX;
    vec4 rayY;
    vec4 rayW;
    vec4 eye;                  // xyz: the view's origin
    vec4 front;                // xyz: the view's direction
} pc;

float linearise(float z) {
    float n = pc.zNearFarFogStrength.x;
    float f = pc.zNearFarFogStrength.y;
    // Vulkan: ndc.z = z in [0,1]. Inverse of the standard z-mapping: a frustum
    // writes the reciprocal of the depth, the box of a parallel projection
    // (SceneDefinition::orthogonal) the depth itself.
    return mix((n * f) / (f - z * (f - n)), mix(n, f, z), pc.invViewport.z);
}

/** The map z of the water's surface above `xy`, waves and all */
float WaterSurfaceZ(vec2 xy) {
    int waves = int(pc.thresholds.y + 0.5);
    if (waves < 2)
        return kWaterSurfaceZ;
    // The waves move the surface sideways a little too: the point of the
    // surface above `xy` comes from about `xy` less that shift
    vec3 d = waves >= 3 ? WaterDisplacement3(waveTextureArray, xy)
                        : WaterDisplacement2(waveTextureArray, xy);
    vec2 origin = xy - d.xy;
    d = waves >= 3 ? WaterDisplacement3(waveTextureArray, origin)
                   : WaterDisplacement2(waveTextureArray, origin);
    return kWaterSurfaceZ + d.z;
}

/** The map position of the point `viewDepth` along the view ray through `texel` */
vec3 WorldPosition(vec2 texel, float viewDepth) {
    // The scene is drawn with its viewport upside down (SetSceneViewport)
    vec2 ndc = vec2(texel.x * pc.invViewport.x * 2.0 - 1.0,
                    1.0 - texel.y * pc.invViewport.y * 2.0);
    vec4 p = pc.rayX * ndc.x + pc.rayY * ndc.y + pc.rayW;
    vec3 dir = p.xyz / p.w - pc.eye.xyz;
    return pc.eye.xyz + dir * (viewDepth / dot(dir, pc.front.xyz));
}

void main() {
    vec2 invRes = pc.invViewport.xy;
    vec2 texCoord = gl_FragCoord.xy * invRes;
    float fogDistance = pc.zNearFarFogStrength.z;
    float strength = pc.zNearFarFogStrength.w;
    float threshold = pc.thresholds.x;

    float zC = linearise(texture(depthTexture, texCoord).r);
    float zR = linearise(texture(depthTexture, texCoord + vec2(invRes.x, 0.0)).r);
    float zL = linearise(texture(depthTexture, texCoord - vec2(invRes.x, 0.0)).r);
    float zU = linearise(texture(depthTexture, texCoord + vec2(0.0, invRes.y)).r);
    float zD = linearise(texture(depthTexture, texCoord - vec2(0.0, invRes.y)).r);

    float laplacian = abs(4.0 * zC - zR - zL - zU - zD);

    // Normalise the Laplacian by the closest tap, not the centre. At a
    // silhouette against the sky, the centre on the sky side sits at the
    // far plane (z ≈ 1, linearised ≈ zFar) and its `distanceFade` would
    // otherwise crush the alpha to zero — making outlines disappear on the
    // sky side of every voxel boundary that meets the sky. Using the
    // nearest tap makes the edge belong to the foreground surface that
    // owns it, so both sides of the silhouette paint identically.
    float zNearest = zC;
    ivec2 nearestOffset = ivec2(0, 0);
    if (zR < zNearest) { zNearest = zR; nearestOffset = ivec2(1, 0); }
    if (zL < zNearest) { zNearest = zL; nearestOffset = ivec2(-1, 0); }
    if (zU < zNearest) { zNearest = zU; nearestOffset = ivec2(0, 1); }
    if (zD < zNearest) { zNearest = zD; nearestOffset = ivec2(0, -1); }

    float ratio = laplacian / max(zNearest, 0.01);

    // The stencil texel under the nearest tap, the taps being a texel apart
    ivec2 stencilSize = textureSize(stencilTexture, 0);
    ivec2 nearestTexel = clamp(ivec2(gl_FragCoord.xy) + nearestOffset,
                               ivec2(0), stencilSize - 1);
    bool outlined =
        (texelFetch(stencilTexture, nearestTexel, 0).r & kStencilBitNoOutline) == 0u;

    // Above the water only: the surface that owns the edge, at its texel's centre
    if (outlined && pc.invViewport.w > 0.5) {
        vec3 p = WorldPosition(vec2(nearestTexel) + 0.5, zNearest);
        outlined = p.z < WaterSurfaceZ(p.xy) - kWaterSurfaceEpsilon;
    }

    float edge = outlined ? smoothstep(threshold, threshold * 4.0, ratio) : 0.0;
    float distanceFade = 1.0 - smoothstep(fogDistance * 0.6, fogDistance, zNearest);
    float alpha = clamp(edge * distanceFade * strength, 0.0, 1.0);

    fragColor = vec4(0.0, 0.0, 0.0, alpha);
}
