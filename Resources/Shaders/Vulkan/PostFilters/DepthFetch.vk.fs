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

// The single-sample counterpart of DepthResolve.vk.fs: writes the raw [0,1]
// depth of a single-sample depth attachment into an R32_SFLOAT colour target.
// See DepthResolve.vk.fs for why the readers are given a colour image.

#version 450

layout(location = 0) out float fragDepth;

layout(set = 0, binding = 0) uniform sampler2D depthTexture;

void main() {
    fragDepth = texelFetch(depthTexture, ivec2(gl_FragCoord.xy), 0).r;
}
