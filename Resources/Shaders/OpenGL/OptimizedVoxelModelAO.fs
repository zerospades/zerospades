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

uniform sampler2D ambientOcclusionTexture;

// layout of AmbientOcclusion.png: a square atlas of square tiles, one per AO ID
const float kAtlasSize = 256.0;
const float kTileSize = 16.0;
const float kTilesPerRow = kAtlasSize / kTileSize;

// normalizedAOID: AO ID read from the model texture's alpha (0.0 to 1.0)
float EvaluateVoxelModelAO(float normalizedAOID, vec2 faceCoord) {
	// round to the nearest integer so float error cannot select the wrong tile
	float aoId = floor(normalizedAOID * 255.0 + 0.5);

	// tile column and row of this AO ID in the atlas
	float aoX = mod(aoId, kTilesPerRow) / kTilesPerRow;
	float aoY = floor(aoId / kTilesPerRow) / kTilesPerRow;

	// map the face from the first to the last texel center of the tile
	vec2 coord = vec2(aoX, aoY);
	coord += fract(faceCoord) * ((kTileSize - 1.0) / kAtlasSize);
	coord += 0.5 / kAtlasSize;

	return texture2D(ambientOcclusionTexture, coord).x;
}