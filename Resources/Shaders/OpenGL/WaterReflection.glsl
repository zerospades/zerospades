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

// The water's reflection, as Water2.fs and Water3.fs compute it. They differ
// only in the constants they pass in.

float GGXDistribution(float m, float dotHalf);
vec3 ComputeHalfVector(vec3 eyeVec, vec3 lightVec);

// The mip bias for far surfaces, in [0, 2]. `ongoing` is the eye's ray (unit length).
float WaterLodBias(vec3 ongoing) {
	return clamp(log2(1.0 / ongoing.z), 0.0, 2.0);
}

// How much the water mirrors what is above it, flattened where `lodBias` is high.
// `dotNV` is the dot product of the wave's normal (negated) and the eye's ray.
float WaterReflectivity(float dotNV, float lodBias) {
	float reflective = clamp(1.0 - dotNV, 0.0, 1.0);
	float linearReflective = reflective;
	reflective *= reflective;
	reflective *= reflective;
	return mix(reflective, linearReflective * 0.6, clamp(lodBias * 0.13 - 0.13, 0.0, 1.0));
}

// The sun's specular reflection. `roughnessScale` scales the roughness and `maxSpecular` limits the result.
// CookTorrance can't be used here: its Fresnel and visibility terms are tuned for higher roughness values.
float WaterSunSpecular(vec3 wave, vec3 ongoing, float dotNV, float reflective,
                       float roughnessScale, float maxSpecular) {
	vec3 lightVec = vec3(0.0, 1.0, 1.0);
	vec3 halfVec = ComputeHalfVector(ongoing, lightVec);

	float dotNL = max(dot(wave, lightVec), 0.0);
	float dotNH = max(dot(wave, halfVec), 0.00001);

	// distribution
	float m = (0.002 + 0.0003 / (abs(ongoing.z) + 0.0006)) * roughnessScale; // roughness
	float spec = GGXDistribution(m, dotNH);

	// fresnel
	spec *= reflective;

	// geometric shadowing (Kelemen)
	float visibility = (dotNL * dotNV) / (dotNH * dotNH);
	spec *= max(0.0, visibility);

	// limit brightness (flickering specular reflection might cause seizure to some people)
	return min(spec, maxSpecular);
}