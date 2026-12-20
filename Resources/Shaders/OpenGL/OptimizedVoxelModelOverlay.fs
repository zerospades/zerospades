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

varying vec4 textureCoord;
varying float flatShading;

uniform sampler2D ambientOcclusionTexture;
uniform sampler2D modelTexture;
uniform vec3 customColor;
uniform bool outputIsLinear; // 1 when the framebuffer encodes sRGB by itself
uniform float modelOpacity;

float EvaluateVoxelModelAO(float normalizedAOID, vec2 faceCoord);

const float kAmbientIntensity = 0.55;
const float kSunIntensity = 0.6; // same value as in Common.fs

void main() {
	vec4 texData = texture2D(modelTexture, textureCoord.xy);

	// Emissive material flag is encoded in AOID
	bool isEmissive = (texData.w == 1.0);

	// model color
	vec3 color = texData.xyz;
	if (dot(color, vec3(1.0)) < 0.0001)
		color = customColor;

	// linearize
	color *= color;

	// ambient occlusion
	float ao = EvaluateVoxelModelAO(texData.w, textureCoord.zw);

	if (!isEmissive)
		color *= vec3(kAmbientIntensity * ao + kSunIntensity * flatShading);

	if (!outputIsLinear)
		color = sqrt(color);

	gl_FragColor = vec4(color, modelOpacity);
}