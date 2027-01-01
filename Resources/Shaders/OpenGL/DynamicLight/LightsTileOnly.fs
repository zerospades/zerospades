/*
 Copyright (c) 2026 Fran6nd, ZeroSpades developers.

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

// The dynamic lights, for the fragment shaders that light with them but can afford
// neither walking the map nor its sampler, the water's with its reflections traced
// (`Water3`), which already samples 16 textures: a point is lit where a spotlight's
// occlusion map proves it lit, and dark elsewhere, which cuts teeth into a shadow's
// edge and along a shore.
#define DYNAMIC_LIGHT_MAP_WALKS 0
#include "Lights.glsl"
