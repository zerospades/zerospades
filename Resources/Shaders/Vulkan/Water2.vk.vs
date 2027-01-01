#version 450
#extension GL_GOOGLE_include_directive : require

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

layout(std140, binding = 5) uniform WaterMatricesUBO {
	mat4 projectionViewModelMatrix;
	mat4 modelMatrix;
	mat4 viewModelMatrix;
	mat4 viewMatrix; // For Water3 SSR
	// PV (without model). v_worldPosition is already world-space here, so
	// applying projectionViewModelMatrix would re-apply the model matrix.
	mat4 projectionViewMatrix;
	vec4 viewOriginVector; // use .xyz
	float fogDistance;
	vec3 _pad0;
} waterMat;

// [x, y]
layout(location = 0) in vec2 positionAttribute;

layout(location = 0) out vec3 v_fogDensity;
layout(location = 1) out vec3 v_screenPosition;
layout(location = 2) out vec3 v_viewPosition;
layout(location = 3) out vec3 v_worldPosition;
layout(location = 4) out vec2 v_worldPositionOriginal;
// The height of the water's surface, before the waves move it up or down
layout(location = 5) out float v_surfaceHeight;

// Wave texture array for displacement
layout(binding = 8) uniform sampler2DArray waveTextureArray;

#include "WaterSurface.glsl"

// Fog computation from OpenGL Fog.vs
vec4 ComputeFogDensity(float poweredLength) {
	return vec4(min(poweredLength / (waterMat.fogDistance * waterMat.fogDistance), 1.0));
}

vec3 DisplaceWater(vec2 worldPos) {
	return WaterDisplacement2(waveTextureArray, worldPos);
}

void main() {
	vec4 vertexPos = vec4(positionAttribute.xy, 0.0, 1.0);

	v_worldPosition = (waterMat.modelMatrix * vertexPos).xyz;
	v_worldPositionOriginal = v_worldPosition.xy;
	v_surfaceHeight = v_worldPosition.z;
	v_worldPosition += DisplaceWater(v_worldPositionOriginal);
	v_viewPosition = (waterMat.viewMatrix * vec4(v_worldPosition, 1.0)).xyz;

	gl_Position = waterMat.projectionViewMatrix * vec4(v_worldPosition, 1.0);
	v_screenPosition = gl_Position.xyw;
	// Vulkan texture coordinates: y=0 at top, y=1 at bottom (opposite of OpenGL)
	v_screenPosition.x = (v_screenPosition.x + v_screenPosition.z) * 0.5;
	v_screenPosition.y = (v_screenPosition.z - v_screenPosition.y) * 0.5;

	vec2 horzRelativePos = v_worldPosition.xy - waterMat.viewOriginVector.xy;
	float horzDistance = dot(horzRelativePos, horzRelativePos);
	v_fogDensity = ComputeFogDensity(horzDistance).xyz;
}
