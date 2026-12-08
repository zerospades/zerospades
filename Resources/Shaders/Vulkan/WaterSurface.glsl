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

// How the waves move the water's surface, as Water2.vk.vs (r_water 2) and
// Water3.vk.vs (r_water 3) move it: the offset of the surface's point above
// `worldPos`, its z the height, which grows downwards as the map's does. Each
// takes the wave texture array (VulkanWaterRenderer's) to sample.

vec3 WaterDisplacement2(sampler2DArray waveTextureArray, vec2 worldPos) {
	vec4 waveCoord = worldPos.xyxy * vec4(vec2(0.08), vec2(0.15704))
		+ vec4(0.0, 0.0, 0.754, 0.1315);

	vec2 waveCoord2 = worldPos.xy * 0.02344 + vec2(0.154, 0.7315);

	float wave = textureLod(waveTextureArray, vec3(waveCoord.xy, 0.0), 0.0).w;
	float disp = mix(-0.1, 0.1, wave) * 0.4;

	float wave2 = textureLod(waveTextureArray, vec3(waveCoord.zw, 1.0), 0.0).w;
	disp += mix(-0.1, 0.1, wave2) * 0.2;

	float wave3 = textureLod(waveTextureArray, vec3(waveCoord2.xy, 2.0), 0.0).w;
	disp += mix(-0.1, 0.1, wave3) * 2.5;

	float waveSmoothed1 = textureLod(waveTextureArray, vec3(waveCoord2.xy, 2.0), 4.0).w;
	float waveSmoothed2 = textureLod(waveTextureArray, vec3(waveCoord2.xy + vec2(1.0 / 16.0, 0.0), 2.0), 3.0).w;
	float waveSmoothed3 = textureLod(waveTextureArray, vec3(waveCoord2.xy + vec2(0.0, 1.0 / 16.0), 2.0), 3.0).w;
	vec2 dispHorz = vec2(waveSmoothed2 - waveSmoothed1, waveSmoothed3 - waveSmoothed1) * -16.0;

	return vec3(dispHorz, disp * 4.0);
}

vec3 WaterDisplacement3(sampler2DArray waveTextureArray, vec2 worldPos) {
	vec4 waveCoord = worldPos.xyxy
		* vec4(vec2(0.04), vec2(0.08704))
		+ vec4(0.0, 0.0, 0.754, 0.1315);

	vec2 waveCoord2 = worldPos.xy * 0.00844 + vec2(0.154, 0.7315);

	float wave = textureLod(waveTextureArray, vec3(waveCoord.xy, 0.0), 0.0).w;
	float disp = mix(-0.1, 0.1, wave) * 1.8;

	float wave2 = textureLod(waveTextureArray, vec3(waveCoord.zw, 1.0), 0.0).w;
	disp += mix(-0.1, 0.1, wave2) * 1.2;

	float wave3 = textureLod(waveTextureArray, vec3(waveCoord2.xy, 2.0), 0.0).w;
	disp += mix(-0.1, 0.1, wave3) * 2.5;

	vec2 waveDerivatives = textureLod(waveTextureArray, vec3(waveCoord2.xy, 2.0), 3.0).xy;
	vec2 dispHorz = (waveDerivatives - 0.5) * -2.0;

	return vec3(dispHorz, disp * 4.0);
}
