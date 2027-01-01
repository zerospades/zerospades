/*
 Copyright (c) 2026 Fran6nd, ZeroSpades developers.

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
#version 450

// The finished scene, in linear light, onto the swapchain image.

layout(set = 0, binding = 0) uniform sampler2D sceneTexture;

layout(push_constant) uniform PushConstants {
	// 1 when the swapchain does not encode sRGB itself
	float encode;
} pc;

layout(location = 0) in vec2 texCoord;

layout(location = 0) out vec4 outColor;

vec3 LinearToSrgb(vec3 c) {
	c = clamp(c, 0.0, 1.0);
	return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
}

void main() {
	vec3 scene = texture(sceneTexture, texCoord).rgb;
	outColor = vec4(pc.encode > 0.5 ? LinearToSrgb(scene) : scene, 1.0);
}
