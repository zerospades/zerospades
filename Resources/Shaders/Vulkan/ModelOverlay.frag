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

// GL's OptimizedVoxelModelOverlay.fs and its Phys and Outlines siblings in one.
// The target is UNORM and the 2D layer reads its bytes as sRGB-encoded, so the
// colour leaves as GL's does into a framebuffer that does not encode it: sqrt.

#version 450

layout(set = 0, binding = 0) uniform sampler2D ambientOcclusionAtlas;

layout(push_constant) uniform OverlayConstants {
	mat4 clipMatrix;
	vec4 axisX;
	vec4 axisY;
	vec4 axisZ;
	vec4 customColorMode;
} overlay;

layout(location = 0) in vec3 vertexColor;
layout(location = 1) in vec3 overlayNormal;
layout(location = 2) in vec2 ambientOcclusionCoord;

layout(location = 0) out vec4 fragColor;

const float ambientLevel = 0.55;
const float sunLevel = 0.6;
const vec3 sunLightDirection = vec3(0.0, 0.70710678, -0.70710678);
const vec3 eyeDirection = vec3(0.0, 1.0, 0.0);
// Stand-in for the world's ambient light: what a reflection sees looking up
// (-Z in overlay space) and looking down.
const vec3 skyLight = vec3(1.0);
const vec3 groundLight = vec3(0.0);

float OrenNayar(float sigma, float dotLight, float dotEye) {
	float sigma2 = sigma * sigma;
	float A = 1.0 - 0.5 * sigma2 / (sigma2 + 0.33);
	float B = 0.45 * sigma2 / (sigma2 + 0.09);
	float scale = 1.0 / A;
	float scaledB = B * scale;

	vec2 dotLightEye = clamp(vec2(dotLight, dotEye), 0.0, 1.0);
	vec2 sinLightEye = sqrt(1.0 - dotLightEye * dotLightEye);

	float alphaSin = max(sinLightEye.x, sinLightEye.y);
	float betaCos = max(dotLightEye.x, dotLightEye.y);
	float betaSin = min(sinLightEye.x, sinLightEye.y);
	float betaTan = betaSin / max(betaCos, 0.00001);

	vec4 vecs = vec4(dotLightEye, sinLightEye);
	float diffCos = max(dot(vecs.xz, vecs.yw), 0.0);

	return dotLight * (1.0 + scaledB * diffCos * alphaSin * betaTan);
}

float GGXDistribution(float m, float dotNH) {
	float m2 = m * m;
	float t = dotNH * dotNH * (m2 - 1.0) + 1.0;
	return m2 / (3.141592653 * t * t);
}

float CookTorrance(vec3 eyeVec, vec3 lightVec, vec3 normal) {
	vec3 halfVec = lightVec + eyeVec;
	halfVec = (dot(halfVec, halfVec) < 0.00000000001) ? vec3(1.0, 0.0, 0.0) : normalize(halfVec);

	float dotNL = max(dot(normal, lightVec), 0.0);
	float dotNV = max(dot(normal, eyeVec), 0.0);
	float dotNH = max(dot(normal, halfVec), 0.00001);
	float dotVH = max(dot(eyeVec, halfVec), 0.0);

	float m = 0.3;
	float distribution = GGXDistribution(m, dotNH);

	float fresnel2 = 1.0 - dotVH;
	float fresnel = 0.03 + 0.1 * fresnel2 * fresnel2;

	float a = m * 0.7978, ia = 1.0 - a;
	float visibility = (dotNL * ia + a) * (dotNV * ia + a);
	visibility = 0.25 / max(visibility, 0.00001);

	return distribution * fresnel * visibility;
}

void main() {
	float mode = overlay.customColorMode.w;
	if (mode > 1.5) {
		// The outline: black, whatever the target encodes
		fragColor = vec4(0.0, 0.0, 0.0, 1.0);
		return;
	}

	vec3 color = vertexColor;
	if (dot(color, vec3(1.0)) < 0.0001)
		color = overlay.customColorMode.xyz;
	color *= color; // linearize

	float ao = texture(ambientOcclusionAtlas, ambientOcclusionCoord).x;
	vec3 normal = normalize(overlayNormal);
	float dotNL = max(dot(normal, sunLightDirection), 0.0);

	if (mode < 0.5) {
		color *= vec3(ambientLevel * ao + sunLevel * dotNL);
	} else {
		float dotNV = max(dot(normal, eyeDirection), 0.0);

		float fresnel2 = 1.0 - dotNV;
		float fresnel = 0.03 + 0.1 * fresnel2 * fresnel2;

		vec3 diffuseShading = vec3(ambientLevel * ao);

		vec3 reflectDir = reflect(-eyeDirection, normal);
		float skyFactor = clamp(0.5 - 0.5 * reflectDir.z, 0.0, 1.0);
		vec3 specularShading = mix(groundLight, skyLight, skyFactor) * ao;

		if (dotNL > 0.0) {
			diffuseShading += OrenNayar(0.8, dotNL, dotNV) * sunLevel;
			color += CookTorrance(eyeDirection, sunLightDirection, normal) * sunLevel;
		}

		color = mix(diffuseShading * color, specularShading, fresnel);
		color = max(color, 0.0);
	}

	fragColor = vec4(sqrt(color), 1.0);
}
