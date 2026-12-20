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
 along with ZeroSpades.  If not, see <http://www.gnu.org/licenses/>.

 */

// What Water2.vs and Water3.vs share: everything but the scale of the waves.
// The including shader must enable GL_EXT_texture_array on its first line, and
// define `DisplaceWater` below this include.

uniform mat4 projectionViewMatrix;
uniform mat4 modelMatrix;
uniform mat4 viewMatrix;
uniform vec3 viewOriginVector;

// [x, y]
attribute vec2 positionAttribute;

varying vec3 fogDensity;
varying vec3 screenPosition;
varying vec3 viewPosition;
varying vec3 worldPosition;
varying vec2 worldPositionOriginal;
// The height of the water's surface, before the waves move it up or down
varying float surfaceHeight;

uniform sampler2DArray waveTextureArray;

void PrepareShadow(vec3 worldOrigin, vec3 normal);
vec4 ComputeFogDensity(float poweredLength);

// How far the waves move a point of the surface: sideways in `xy`, up or down in `z`.
vec3 DisplaceWater(vec2 worldPos);

void main() {
	vec4 vertexPos = vec4(positionAttribute.xy, 0.0, 1.0);

	worldPosition = (modelMatrix * vertexPos).xyz;
	worldPositionOriginal = worldPosition.xy;
	surfaceHeight = worldPosition.z;
	worldPosition += DisplaceWater(worldPositionOriginal);
	viewPosition = (viewMatrix * vec4(worldPosition, 1.0)).xyz;

	gl_Position = projectionViewMatrix * vec4(worldPosition, 1.0);
	screenPosition = gl_Position.xyw;
	screenPosition.xy = (screenPosition.xy + screenPosition.z) * 0.5;

	vec2 horzRelativePos = worldPosition.xy - viewOriginVector.xy;
	float horzDistance = dot(horzRelativePos, horzRelativePos);
	fogDensity = ComputeFogDensity(horzDistance).xyz;

	PrepareShadow(worldPosition, vec3(0.0, 0.0, -1.0));
}