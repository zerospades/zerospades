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
varying vec3 overlayNormal;

uniform sampler2D ambientOcclusionTexture;
uniform sampler2D modelTexture;
uniform vec3 customColor;
uniform vec3 sunLightDirection;
uniform vec3 eyeDirection;
uniform bool outputIsLinear; // 1 when the framebuffer encodes sRGB by itself
uniform float modelOpacity;

float EvaluateVoxelModelAO(float normalizedAOID, vec2 faceCoord);

float OrenNayar(float sigma, float dotLight, float dotEye);
float CookTorrance(vec3 eyeVec, vec3 lightVec, vec3 normal);
float EvaluateFresnel(float cosTheta);

const float kAmbientIntensity = 0.55;
const float kSunIntensity = 0.6; // same value as in Common.fs

// Stand-in for the world's ambient light: what a reflection sees looking up
// (-Z in overlay space) and looking down.
const vec3 skyLight = vec3(1.0);
const vec3 groundLight = vec3(0.0);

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

	// diffuse shading from the ambient light
	vec3 diffuseShading = vec3(kAmbientIntensity * ao);

	vec3 normal = normalize(overlayNormal);
	float dotNL = flatShading;
	float dotNV = max(dot(normal, eyeDirection), 0.0);

	// fresnel term
	float fresnel = EvaluateFresnel(dotNV);

	// specular shading (blurred reflections, assuming roughness is high)
	vec3 reflectDir = reflect(-eyeDirection, normal);
	float skyFactor = clamp(0.5 - 0.5 * reflectDir.z, 0.0, 1.0);
	vec3 specularShading = mix(groundLight, skyLight, skyFactor) * ao;

	// diffuse/specular shading for the sunlight
	if (!isEmissive && dotNL > 0.0) {
		float sunDiffuseShading = OrenNayar(0.8, dotNL, dotNV);
		float sunSpecularShading = CookTorrance(eyeDirection, sunLightDirection, normal);

		diffuseShading += sunDiffuseShading * kSunIntensity;
		color += sunSpecularShading * kSunIntensity;
	}

	// apply diffuse/specular shading
	if (!isEmissive)
		color = mix(diffuseShading * color, specularShading, fresnel);

	color = max(color, 0.0);

	if (!outputIsLinear)
		color = sqrt(color);

	gl_FragColor = vec4(color, modelOpacity);
}