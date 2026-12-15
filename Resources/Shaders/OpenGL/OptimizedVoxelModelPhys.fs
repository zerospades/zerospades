/*
 Copyright (c) 2013 yvt

 This file is part of OpenSpades.

 OpenSpades is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 OpenSpades is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with OpenSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

varying vec4 textureCoord;
varying vec3 fogDensity;
varying float flatShading;

varying vec3 viewSpaceCoord;
varying vec3 viewSpaceNormal;
varying vec3 reflectionDir;

uniform vec3 viewSpaceLight;

uniform sampler2D ambientOcclusionTexture;
uniform sampler2D modelTexture;
uniform vec3 fogColor;
uniform vec3 customColor;
uniform float modelOpacity;

// When true, lights the model from every direction at once (the model editor);
// when false, keeps the sun. See SceneDefinition::flatModelLighting.
uniform bool flatLighting;

float EvaluateSunIntensity();
vec3 EvaluateAmbientLight(float detailAmbientOcclusion);
vec3 EvaluateDirectionalAmbientLight(float detailAmbientOcclusion, vec3 direction);
float EvaluateVoxelModelAO(float normalizedAOID, vec2 faceCoord);

float OrenNayar(float sigma, float dotLight, float dotEye);
float CookTorrance(vec3 eyeVec, vec3 lightVec, vec3 normal);
float EvaluateFresnel(float cosTheta);

void main() {
	vec4 texData = texture2D(modelTexture, textureCoord.xy);

	// Emissive material flag is encoded in AOID
	bool isEmissive = (texData.w == 1.0);

	// model color
	gl_FragColor = vec4(texData.xyz, 1.0);
	if (dot(gl_FragColor.xyz, vec3(1.0)) < 0.0001)
		gl_FragColor.xyz = customColor;

	// linearize
	gl_FragColor.xyz *= gl_FragColor.xyz;

	// ambient occlusion
	float ao = EvaluateVoxelModelAO(texData.w, textureCoord.zw);

	vec3 diffuseShading = EvaluateAmbientLight(ao);
	float directionalWeight = flatLighting ? 0.0 : 1.0;
	float shadowing = EvaluateSunIntensity() * directionalWeight;

	vec3 eyeVec = -normalize(viewSpaceCoord);
	vec3 normal = normalize(viewSpaceNormal);

	float dotNL = flatShading;
	float dotNV = max(dot(normal, eyeVec), 0.0);

	// fresnel term
	float fresnel = EvaluateFresnel(dotNV) * directionalWeight;

	// specular shading (blurred reflections, assuming roughness is high)
	vec3 reflectWS = normalize(reflectionDir);
	vec3 specularShading = EvaluateDirectionalAmbientLight(ao, reflectWS);

	// diffuse/specular shading for sunlight
	if (!isEmissive && shadowing > 0.0 && dotNL > 0.0) {
		float sunDiffuseShading = OrenNayar(0.8, dotNL, dotNV);
		float sunSpecularShading = CookTorrance(eyeVec, viewSpaceLight, normal);

		diffuseShading += sunDiffuseShading * shadowing;
		gl_FragColor.xyz += sunSpecularShading * shadowing;
	}

	// Omnidirectional: every face reaches full albedo, so one colour stays one
	// colour whichever way its faces point. Ambient occlusion is kept, being a
	// soft corner cue rather than the hard per-face step the sun term creates.
	if (flatLighting)
		diffuseShading = vec3(ao);

	// apply diffuse/specular shading
	if (!isEmissive)
		gl_FragColor.xyz = mix(diffuseShading * gl_FragColor.xyz, specularShading, fresnel);

	// apply fog fading
	gl_FragColor.xyz = mix(gl_FragColor.xyz, fogColor, fogDensity);

	// guard against negative values
	gl_FragColor.xyz = max(gl_FragColor.xyz, 0.0);

	// gamma correct
#if !LINEAR_FRAMEBUFFER
	gl_FragColor.xyz = sqrt(gl_FragColor.xyz);
#endif

#if USE_HDR
	// somehow denormal occurs, so detect it here and remove
	// (denormal destroys screen)
	if (gl_FragColor.xyz != gl_FragColor.xyz)
		gl_FragColor.xyz = vec3(0.0);
#endif

	// Only valid in the ghost pass - Blending is disabled for most models
	gl_FragColor.w = modelOpacity;
}