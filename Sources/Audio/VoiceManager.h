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

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include <Client/IAudioChunk.h>
#include <Client/IAudioDevice.h>
#include <Core/Math.h>
#include <Core/RefCountedObject.h>

namespace spades {
	namespace audio {
		inline float Seconds(std::chrono::steady_clock::duration d) {
			return std::chrono::duration<float>(d).count();
		}

		/** How loud a sound is over its length, to rank the voices that play it. */
		class SoundEnvelope {
			float duration = 0.0F;
			std::vector<float> levels;

		public:
			SoundEnvelope() = default;
			/**
			 * A sound of `frames` frames at `rate` Hz. `samples` holds them as interleaved
			 * 16-bit PCM, or is null when the levels are not known.
			 */
			SoundEnvelope(const int16_t* samples, std::size_t frames, int channels, int rate);

			float GetDuration() const { return duration; }
			/** The loudest RMS level the sound still reaches from `t` seconds on. */
			float GetLevelAfter(float t) const;
		};

		enum class VoiceKind { World, Local3D, Local2D };

		/** A sound to play. */
		struct VoiceRequest {
			Handle<client::IAudioChunk> chunk;
			/** Of `chunk`, which owns it. */
			const SoundEnvelope* envelope = nullptr;
			Vector3 origin;
			client::AudioParam param;
			VoiceKind kind = VoiceKind::World;
			/** See `IAudioDevice::SetPlayTag`. */
			int tag = 0;
			/** See `IAudioDevice::SetPlayEmitter`. */
			int emitter = 0;
		};

		/** What plays the voices: a fixed set of sources, numbered from 0. */
		class IVoiceOutput {
		protected:
			~IVoiceOutput() = default;

		public:
			/**
			 * `offset` is in seconds of the sound; `gain` already holds its volume;
			 * `obstruction` goes from 0, heard clear, to 1, fully hidden.
			 */
			virtual void StartSource(int source, const VoiceRequest& request, float offset,
									 float gain, float obstruction) = 0;
			virtual void StopSource(int source) = 0;
			virtual void SetSourceGain(int source, float gain) = 0;
			/** Of a world source. */
			virtual void SetSourceOrigin(int source, const Vector3& origin) = 0;
			virtual void SetSourceObstruction(int source, float obstruction) = 0;

			/** Whether obstruction is rendered at all; `IsBlocked` is not called otherwise. */
			virtual bool CanObstruct() = 0;
			virtual bool IsBlocked(const Vector3& from, const Vector3& to) = 0;
		};

		/**
		 * Decides which of the requested sounds are heard. Each one is a voice, which holds
		 * a source only while it is among the most audible; otherwise it is virtual and
		 * costs the output nothing.
		 */
		class VoiceManager {
		public:
			using Clock = std::chrono::steady_clock;

			/** Counters since the last `TakeStats`, then the voices held now. */
			struct Stats {
				int submitted = 0, culled = 0, merged = 0, capped = 0, dropped = 0;
				int deferred = 0, promoted = 0, stolen = 0, rays = 0;
				int live = 0, waiting = 0;
			};

			VoiceManager(IVoiceOutput& output, int sources);

			void Submit(const VoiceRequest& request, Clock::time_point now);
			/** Fades out and stops every voice submitted with `tag`. */
			void StopTagged(int tag, Clock::time_point now);
			/**
			 * Stops every fading voice now and drops the virtual ones, for when the world
			 * changes: no frame may come to finish a fade, and the positions are the old
			 * world's.
			 */
			void LeaveWorld();
			/**
			 * Says where `emitter` is now: the world voices it started close to itself
			 * move along with it.
			 */
			void MoveEmitter(int emitter, const Vector3& position);
			/** Forgets what was tested against the previous map. */
			void ResetObstruction();
			/** Once per frame. */
			void Update(const Vector3& listener, Clock::time_point now);

			const Vector3& GetListener() const { return listener; }
			/** Voices that may play at once; the remaining sources are spare. */
			std::size_t GetBudget() const { return budget; }
			Stats TakeStats();

		private:
			struct Voice : VoiceRequest {
				Clock::time_point start;
				/** Playback time. */
				float duration = 0.0F;
				/** Removed by the next `Reap`. */
				bool dead = false;
				/** It follows its emitter, at `emitterOffset` from it. */
				bool attached = false;
				Vector3 emitterOffset;
				int source = -1;
				/** Multiplies the volume, for fades. */
				float gainScale = 1.0F;
				bool fadingIn = false;
				bool fadingOut = false;
				/** Once faded out it waits as a virtual voice, instead of ending. */
				bool parking = false;
				Clock::time_point fadeStart;
				float fadeFrom = 1.0F;
				float score = 0.0F;
				/**
				 * The corners of the cube around `origin` whose ray from `rayEye` was
				 * blocked, as of `rayTime`.
				 */
				std::uint8_t blocked = 0;
				bool rayTested = false;
				/** Which half of the corners the next refresh casts. */
				bool rayPhase = false;
				Clock::time_point rayTime;
				Vector3 rayEye;
				/** The share of the corners that are blocked, as the output has it. */
				float obstruction = 0.0F;
			};

			float Level(const Voice& v, Clock::time_point now) const;
			float Score(const Voice& v, Clock::time_point now) const;

			void Detach(Voice& v);
			void Release(Voice& v);
			void Park(Voice& v);
			void FadeOut(Voice& v, Clock::time_point now);
			void SetGainScale(Voice& v, float scale);
			void Reap(Clock::time_point now);

			bool Merge(const Voice& v, Clock::time_point now);
			bool MakeRoom(const Voice& v);
			bool CapEmitter(const Voice& v, Clock::time_point now);
			bool TryStart(Voice& v, Clock::time_point now);
			void Start(Voice& v, Clock::time_point now);

			void UpdateFades(Clock::time_point now);
			void Promote(Clock::time_point now);

			void CastRays(Voice& v, std::uint8_t corners, Clock::time_point now);
			void InitObstruction(Voice& v, Clock::time_point now);
			void RefreshObstruction(Clock::time_point now);

			IVoiceOutput& output;
			/** In start order. */
			std::vector<Voice> voices;
			std::vector<int> freeSources;
			/** Where each emitter was last said to be. */
			std::unordered_map<int, Vector3> emitters;
			std::size_t budget;
			Vector3 listener = MakeVector3(0, 0, 0);
			/** Obstruction rays left for the current frame. */
			int raysLeft;
			Stats stats;
		};
	} // namespace audio
} // namespace spades
