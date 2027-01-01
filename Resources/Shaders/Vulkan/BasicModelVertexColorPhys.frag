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

#version 450
#extension GL_GOOGLE_include_directive : require

#include "SceneView.glsl"


layout(location = 0) in vec4 color;           // xyz = vertexColor, w = sun lambert
layout(location = 1) in vec3 ambientLight;     // hemisphere ambient fallback
layout(location = 2) in vec3 customColor;
layout(location = 3) in vec3 shadowCoord;
layout(location = 4) in vec3 fogDensity;
layout(location = 5) in vec3 inFogColor;
layout(location = 6) in vec3 viewSpaceCoord;
layout(location = 7) in vec3 viewSpaceNormal;
layout(location = 8) in vec3 reflectionDir;
layout(location = 9) in vec3 aoCoord;          // 3D coords into AO texture
layout(location = 10) in vec3 radiosityTextureCoord;
layout(location = 11) in vec3 normalVarying;
layout(location = 12) in float waterClip;      // <0 = below the reflection plane
// World-space position, where the dynamic lights are evaluated
layout(location = 13) in vec3 worldPosition;
layout(location = 14) in vec2 ambientOcclusionCoord; // 2D coords into the AO atlas

layout(location = 0) out vec4 fragColor;

#include "SceneLight/Lights.glsl"
#include "SceneLight/MapLight.glsl"
#include "SceneAmbientOcclusion.glsl"
#include "SceneLight/ModelShadow.glsl"

// Oren-Nayar diffuse BRDF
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
	float betaCos2 = betaCos * betaCos;
	float betaTan = 1.0 / sqrt(betaCos2 / max(1.0 - betaCos2, 0.001));

	vec4 vecs = vec4(dotLightEye, sinLightEye);
	float diffCos = dot(vecs.xz, vecs.yw);

	return dotLight * (1.0 + scaledB * diffCos * alphaSin * betaTan);
}

// GGX microfacet distribution
float GGXDistribution(float m, float dotHalf) {
	float m2 = m * m;
	float t = dotHalf * dotHalf * (m2 - 1.0) + 1.0;
	return m2 / (3.141592653 * t * t);
}

// Cook-Torrance specular BRDF
float CookTorrance(vec3 eyeVec, vec3 lightVec, vec3 normal) {
	vec3 halfVec = lightVec + eyeVec;
	halfVec = (dot(halfVec, halfVec) < 0.00000000001)
		? vec3(1.0, 0.0, 0.0) : normalize(halfVec);

	float dotNL = max(dot(normal, lightVec), 0.001);
	float dotNV = max(dot(normal, eyeVec), 0.001);
	float dotNH = max(dot(normal, halfVec), 0.001);
	float dotVH = max(dot(eyeVec, halfVec), 0.001);

	float m = 0.3;
	float distribution = GGXDistribution(m, dotNH);

	float fresnel2 = 1.0 - dotVH;
	float fresnel = 0.03 + 0.1 * fresnel2 * fresnel2;

	float a = m * 0.7978, ia = 1.0 - a;
	float visibility = (dotNL * ia + a) * (dotNV * ia + a);
	visibility = 0.25 / visibility;

	return distribution * fresnel * visibility;
}

void main() {
	// Reflection pass: discard fragments below the water plane so underwater
	// players never enter the mirror (waterClip is +inf-based in the scene pass).
	if (waterClip < 0.0)
		discard;

	// Evaluate map shadow
	float shadow = MapShadowVisibility(shadowCoord);
	shadow *= ModelShadowVisibilityAt(worldPosition); // model-on-model cascades (set 1), as the basic shader does

	vec3 vertexColor = color.xyz;

	// Team color substitution
	if (dot(vertexColor, vec3(1.0)) < 0.0001) {
		vertexColor = customColor;
	}

	// Linearize
	vertexColor *= vertexColor;

	// The map's and the sky's light, through the model's own ambient
	// occlusion (GL OptimizedVoxelModelPhys.fs EvaluateAmbientLight)
	vec3 nrm = normalize(normalVarying);
	float detailAO = texture(ambientOcclusionAtlas, ambientOcclusionCoord).x;

	const float ssao = SceneAmbientOcclusion();
	fragColor = vec4(vertexColor, 1.0);
	vec3 diffuseShading = MapAmbientLight(radiosityTextureCoord, aoCoord, nrm, detailAO, ssao);
	// Omnidirectional (GL OptimizedVoxelModelPhys.fs flatLighting): drop the
	// sun so the two shading branches below fall away, leaving every face at
	// full albedo.
	float flatLighting = sceneView.options.z;
	float shadowing = shadow * (0.6 * sceneSunSky.sunlight) * (1.0 - flatLighting);

	vec3 eyeVec = -normalize(viewSpaceCoord);

	// View-space light (sun direction from the renderer, GetSunDirection)
	vec3 sunDir = normalize(sceneView.sunDirection.xyz);
	vec3 viewSpaceLight = normalize((sceneView.view * vec4(sunDir, 0.0)).xyz);

	float dotNL = max(color.w, 0.001);
	float dotNV = max(dot(viewSpaceNormal, eyeVec), 0.001);

	// Fresnel
	float fresnel2 = 1.0 - dotNV;
	// Reflections are directional too, so they are faded out along with the sun.
	float fresnel = (0.03 + 0.1 * fresnel2 * fresnel2) * (1.0 - flatLighting);

	// What the map and the sky reflect towards the eye
	// (GL OptimizedVoxelModelPhys.fs EvaluateDirectionalAmbientLight)
	vec3 reflectWS = normalize(reflectionDir);
	vec3 specularShading =
	  MapSoftReflections(radiosityTextureCoord, aoCoord, nrm, reflectWS, detailAO, ssao);

	// Sun diffuse/specular
	if (shadowing > 0.0 && dotNL > 0.0) {
		float sunDiffuseShading = OrenNayar(0.8, dotNL, dotNV);
		diffuseShading += sunDiffuseShading * shadowing;

		float sunSpecularShading = CookTorrance(eyeVec, viewSpaceLight, viewSpaceNormal);
		fragColor.xyz += sunSpecularShading * shadowing;
	}

	diffuseShading = mix(diffuseShading, vec3(detailAO), flatLighting);

	// Blend diffuse and specular with Fresnel
	fragColor.xyz = mix(diffuseShading * fragColor.xyz, specularShading, fresnel);
	fragColor.xyz += vertexColor * EvaluateDynamicLights(worldPosition, nrm);

	// Apply fog
	fragColor.xyz = mix(fragColor.xyz, inFogColor, fogDensity);
	fragColor.xyz = max(fragColor.xyz, 0.0);
	// Write linear; it is encoded for display when the scene is presented.
}
