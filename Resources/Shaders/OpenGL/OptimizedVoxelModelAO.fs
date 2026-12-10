uniform sampler2D ambientOcclusionTexture;

// layout of AmbientOcclusion.png: a square atlas of square tiles, one per AO ID
const float kAtlasSize = 256.0;
const float kTileSize = 16.0;
const float kTilesPerRow = kAtlasSize / kTileSize;

// normalizedAOID: AO ID read from the model texture's alpha (0.0 to 1.0)
float EvaluateVoxelModelAO(float normalizedAOID, vec2 faceCoord) {
	// 255.0 turns the normalized alpha back into the byte value
	float aoY = normalizedAOID * (255.0 / kTilesPerRow);
	float aoX = fract(aoY);
	aoY = floor(aoY) / kTilesPerRow;

	// map the face from the first to the last texel center of the tile
	vec2 coord = vec2(aoX, aoY);
	coord += fract(faceCoord) * ((kTileSize - 1.0) / kAtlasSize);
	coord += 0.5 / kAtlasSize;

	return texture2D(ambientOcclusionTexture, coord).x;
}