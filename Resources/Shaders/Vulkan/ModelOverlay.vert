/*
 Copyright (c) 2026 Fran6nd, ZeroSpades developers.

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

// A model drawn flat over the 2D layer (IRenderer::DrawModelOverlay), into a
// target of its own, as GL's OptimizedVoxelModelOverlay.vs draws it. Overlay
// space: X is the screen's X, Z the screen's Y (downwards), -Y away from the
// viewer.

#version 450

layout(push_constant) uniform OverlayConstants {
	mat4 clipMatrix;   // model space (origin added) to the target's clip space
	vec4 axisX;        // xyz: the model matrix's X axis; w: the model's origin.x
	vec4 axisY;        // ... Y axis; w: origin.y
	vec4 axisZ;        // ... Z axis; w: origin.z
	vec4 customColorMode; // xyz: what black voxels take; w: 0 lit, 1 lit physically, 2 outline
} overlay;

layout(location = 0) in uvec3 positionAttribute;
layout(location = 1) in uvec3 colorAttribute;
layout(location = 2) in ivec3 normalAttribute;
layout(location = 3) in uint aoXAttribute;
layout(location = 4) in uint aoYAttribute;

layout(location = 0) out vec3 vertexColor;
layout(location = 1) out vec3 overlayNormal;
layout(location = 2) out vec2 ambientOcclusionCoord;

void main() {
	vec3 origin = vec3(overlay.axisX.w, overlay.axisY.w, overlay.axisZ.w);
	gl_Position = overlay.clipMatrix * vec4(vec3(positionAttribute) + origin, 1.0);

	vertexColor = vec3(colorAttribute) / 255.0;
	overlayNormal = normalize(mat3(overlay.axisX.xyz, overlay.axisY.xyz, overlay.axisZ.xyz) *
	                          vec3(normalAttribute));
	ambientOcclusionCoord = (vec2(aoXAttribute, aoYAttribute) + 0.5) * (1.0 / 256.0);
}
