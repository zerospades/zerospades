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

// The single-sample counterpart of StencilResolve.vk.fs: writes the stencil of
// a depth-stencil attachment, read through its stencil-aspect view, into an
// R8_UINT colour target.

#version 450

layout(location = 0) out uint fragStencil;

layout(set = 0, binding = 0) uniform usampler2D stencilTexture;

void main() {
    fragStencil = texelFetch(stencilTexture, ivec2(gl_FragCoord.xy), 0).r;
}
