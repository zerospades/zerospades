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
 along with OpenSpades.  If not, see <http://www.gnu.org/licenses/>.

 */

#pragma once

#include <Core/Math.h>
#include <Core/RefCountedObject.h>

namespace spades {
	namespace client {
		class IAudioChunk;
		class GameMap;

		struct AudioParam {
			float volume;
			float pitch;
			float referenceDistance;

			AudioParam() {
				volume = 1.0F;
				pitch = 1.0F;
				referenceDistance = 1.0F;
			}
		};

		class IAudioDevice : public RefCountedObject {
		public:
			virtual ~IAudioDevice() {}

			virtual IAudioChunk* RegisterSound(const char* name) = 0;

			/**
			 * Clear the cache of chunks loaded via `RegisterSound`. This method
			 * is merely a hint - the implementation may partially or completely
			 * ignore the request.
			 */
			virtual void ClearCache() {}

			virtual void SetGameMap(GameMap*) = 0;

			virtual void Play(IAudioChunk*, const Vector3& origin, const AudioParam&) = 0;
			virtual void PlayLocal(IAudioChunk*, const Vector3& origin, const AudioParam&) = 0;
			virtual void PlayLocal(IAudioChunk*, const AudioParam&) = 0;

			/**
			 * Tags every sound played from now on with `tag`, until it is set back to
			 * `0`, so that they can be stopped together with `StopTagged`.
			 */
			virtual int SetPlayTag(int tag) {
				(void)tag;
				return 0;
			}

			/** Fades out and stops every sound still playing with `tag`. */
			virtual void StopTagged(int tag) { (void)tag; }

			/**
			 * Marks every sound played from now on as coming from `emitter` (`0`: none),
			 * so that one source of sounds cannot take every voice. Returns the emitter
			 * it replaces. Set it through `AudioEmitterScope`.
			 */
			virtual int SetPlayEmitter(int emitter) {
				(void)emitter;
				return 0;
			}

			virtual void Respatialize(const Vector3& eye, const Vector3& front,
			                          const Vector3& up) = 0;
		};

		/** Sets the play tag for its lifetime, and restores the outer one after. */
		class AudioTagScope {
			IAudioDevice& dev;
			int outer;

		public:
			AudioTagScope(IAudioDevice& dev, int tag) : dev(dev), outer(dev.SetPlayTag(tag)) {}
			~AudioTagScope() { dev.SetPlayTag(outer); }
			AudioTagScope(const AudioTagScope&) = delete;
			AudioTagScope& operator=(const AudioTagScope&) = delete;
		};

		/** Sets the play emitter for its lifetime, and restores the outer one after. */
		class AudioEmitterScope {
			IAudioDevice& dev;
			int outer;

		public:
			AudioEmitterScope(IAudioDevice& dev, int emitter)
			    : dev(dev), outer(dev.SetPlayEmitter(emitter)) {}
			~AudioEmitterScope() { dev.SetPlayEmitter(outer); }
			AudioEmitterScope(const AudioEmitterScope&) = delete;
			AudioEmitterScope& operator=(const AudioEmitterScope&) = delete;
		};
	} // namespace client
} // namespace spades