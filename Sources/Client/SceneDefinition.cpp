/*
 Copyright (c) 2021 yvt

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
 along with OpenSpades.  If not, see <http://www.gnu.org/licenses/>.

 */

#include <algorithm>
#include <cmath>

#include "SceneDefinition.h"

namespace spades {
	namespace client {
		FovTangents SceneDefinition::GetFovTangents() const {
			if (asymmetric)
				return tangents;
			const float x = std::tan(fovX * 0.5F), y = std::tan(fovY * 0.5F);
			return FovTangents{-x, x, -y, y};
		}

		// Both projections are glFrustum's, written with the edge tangents (the
		// edges at the near plane divided by zNear). For a centred view the
		// third column's x and y are zero and this is the matrix it always was.
		Matrix4 SceneDefinition::ToOpenGLProjectionMatrix() const {
			float near = this->zNear;
			float far = this->zFar;
			const FovTangents f = GetFovTangents();
			float c = far - near;

			if (orthogonal) {
				// The same view, without the perspective divide: a box rather
				// than a pyramid, as wide as it is tall times the shape the
				// field of view gives the viewport.
				const float halfHeight = std::max(orthoHeight * 0.5F, 1.0e-4F);
				const float halfWidth = halfHeight * (r / t);
				Matrix4 ortho;
				std::fill(ortho.m, ortho.m + 16, 0.0F);
				ortho.m[0] = 1.0F / halfWidth;
				ortho.m[5] = 1.0F / halfHeight;
				ortho.m[10] = -2.0F / c;
				ortho.m[14] = -(far + near) / c;
				ortho.m[15] = 1.0F;
				return ortho;
			}

			if (orthogonal) {
				// The same view, without the perspective divide: a box rather
				// than a pyramid, as wide as it is tall times the shape the
				// field of view gives the viewport.
				const float halfHeight = std::max(orthoHeight * 0.5F, 1.0e-4F);
				const float halfWidth = halfHeight * (f.right / f.up);
				Matrix4 ortho;
				std::fill(ortho.m, ortho.m + 16, 0.0F);
				ortho.m[0] = 1.0F / halfWidth;
				ortho.m[5] = 1.0F / halfHeight;
				ortho.m[10] = -2.0F / c;
				ortho.m[14] = -(far + near) / c;
				ortho.m[15] = 1.0F;
				return ortho;
			}

			Matrix4 mat;
			mat.m[0] = 2.0F / f.Width();
			mat.m[1] = 0.0F;
			mat.m[2] = 0.0F;
			mat.m[3] = 0.0F;
			mat.m[4] = 0.0F;
			mat.m[5] = 2.0F / f.Height();
			mat.m[6] = 0.0F;
			mat.m[7] = 0.0F;
			mat.m[8] = (f.right + f.left) / f.Width();
			mat.m[9] = (f.up + f.down) / f.Height();
			mat.m[10] = -(far + near) / c;
			mat.m[11] = -1.0F;
			mat.m[12] = 0.0F;
			mat.m[13] = 0.0F;
			mat.m[14] = -(2.0F * far * near) / c;
			mat.m[15] = 0.0F;

			return mat;
		}

		Matrix4 SceneDefinition::ToVulkanProjectionMatrix() const {
			// Vulkan has:
			// - Y-axis flipped (handled by negative viewport height)
			// - Z range [0,1] instead of OpenGL's [-1,1]
			float near = this->zNear;
			float far = this->zFar;
			const FovTangents f = GetFovTangents();
			float c = far - near;

			if (orthogonal) {
				// As ToOpenGLProjectionMatrix's box, its depth running from 0 at
				// the near plane to 1 at the far one.
				const float halfHeight = std::max(orthoHeight * 0.5F, 1.0e-4F);
				const float halfWidth = halfHeight * (f.right / f.up);
				Matrix4 ortho;
				std::fill(ortho.m, ortho.m + 16, 0.0F);
				ortho.m[0] = 1.0F / halfWidth;
				ortho.m[5] = 1.0F / halfHeight;
				ortho.m[10] = -1.0F / c;
				ortho.m[14] = -near / c;
				ortho.m[15] = 1.0F;
				return ortho;
			}

			Matrix4 mat;
			mat.m[0] = 2.0F / f.Width();
			mat.m[1] = 0.0F;
			mat.m[2] = 0.0F;
			mat.m[3] = 0.0F;
			mat.m[4] = 0.0F;
			mat.m[5] = 2.0F / f.Height();
			mat.m[6] = 0.0F;
			mat.m[7] = 0.0F;
			// Y is flipped by the viewport, not here, so up is still up.
			mat.m[8] = (f.right + f.left) / f.Width();
			mat.m[9] = (f.up + f.down) / f.Height();
			mat.m[10] = -far / c;  // Changed for Vulkan Z [0,1]
			mat.m[11] = -1.0F;
			mat.m[12] = 0.0F;
			mat.m[13] = 0.0F;
			mat.m[14] = -(far * near) / c;  // Changed for Vulkan Z [0,1]
			mat.m[15] = 0.0F;

			return mat;
		}

		Matrix4 SceneDefinition::ToViewMatrix() const {
			Matrix4 mat = Matrix4::Identity();
			mat.m[0] = this->viewAxis[0].x;
			mat.m[4] = this->viewAxis[0].y;
			mat.m[8] = this->viewAxis[0].z;
			mat.m[1] = this->viewAxis[1].x;
			mat.m[5] = this->viewAxis[1].y;
			mat.m[9] = this->viewAxis[1].z;
			mat.m[2] = -this->viewAxis[2].x;
			mat.m[6] = -this->viewAxis[2].y;
			mat.m[10] = -this->viewAxis[2].z;

			Vector4 v = mat * this->viewOrigin;
			mat.m[12] = -v.x;
			mat.m[13] = -v.y;
			mat.m[14] = -v.z;

			return mat;
		}
	} // namespace client
} // namespace spades