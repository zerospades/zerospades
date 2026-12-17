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
 along with OpenSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <utility>
#include <vector>

#include "ALDevice.h"
#include "ALFuncs.h"
#include <Client/GameMap.h>
#include <Client/IAudioChunk.h>
#include <Core/AudioStream.h>
#include <Core/Debug.h>
#include <Core/Exception.h>
#include <Core/FileManager.h>
#include <Core/IAudioStream.h>
#include <Core/Settings.h>

DEFINE_SPADES_SETTING(s_volume, "100");
DEFINE_SPADES_SETTING(s_maxPolyphonics, "96");
DEFINE_SPADES_SETTING(s_eax, "1");
DEFINE_SPADES_SETTING(s_alPreciseErrorCheck, "1");
DEFINE_SPADES_SETTING(s_openalDevice, "");
DEFINE_SPADES_SETTING(s_voiceStats, "0");

// lm: seems to be missing for me..
#ifndef ALC_ALL_DEVICES_SPECIFIER
#define ALC_ALL_DEVICES_SPECIFIER 0x1013
#endif

#define ALCheckErrorPrecise()																	   \
	if (s_alPreciseErrorCheck)																	   \
	ALCheckError()

namespace spades {
	namespace audio {

		namespace {
			std::vector<uint8_t>
			ConvertFloatBufferToSignedShort(const std::vector<uint8_t>& bytes) {
				if (bytes.size() & 3)
					SPRaise("Size is invalid");
				std::vector<uint8_t> ret;
				ret.resize(bytes.size() >> 1);

				for (size_t i = 0; i < bytes.size(); i += 4) {
					float inValue = reinterpret_cast<const float*>(bytes.data())[i >> 2];
					int16_t& outValue = reinterpret_cast<std::int16_t*>(ret.data())[i >> 2];
					outValue = static_cast<int16_t>(std::floor(inValue * 32768.0F));
				}

				return ret;
			}

			// volume taper: -20dB (10x gain) per halving of the slider position, the
			// standard curve for perceived loudness (same as an analog volume knob).
			// collapses dB->linear (10^(dB/20)) into one power: volume^log2(10).
			constexpr float kVolumeGainExponent = 3.32192809488736234787F; // log2(10)

			// last volume (0-100) applied to the listener, and the gain it produced.
			int lastVolume = 100;
			float lastGain = 1.0F;

			// called from every SetParam(). Only touches AL state when volume differs from last time.
			void UpdateMasterVolume() {
				int volume = Clamp((int)s_volume, 0, 100);
				if (lastVolume == volume)
					return;
				lastGain = (volume > 0) ? powf((float)volume / 100.0F, kVolumeGainExponent) : 0.0F;
				al::qalListenerf(AL_GAIN, lastGain);
				ALCheckErrorPrecise();
				lastVolume = volume;
			}
		} // namespace

		class ALAudioChunk : public client::IAudioChunk {
			ALuint handle;
			ALuint format;
			float duration = 0.0F;
			std::vector<float> envelope;
			static constexpr int kEnvelopeRate = 50;

		protected:
			virtual ~ALAudioChunk() {
				SPADES_MARK_FUNCTION();

				al::qalDeleteBuffers(1, &handle);
				ALCheckErrorPrecise();
			}

		public:
			ALuint GetHandle() { return handle; }
			ALAudioChunk(IAudioStream* audioStream) {
				SPADES_MARK_FUNCTION();

				std::vector<uint8_t> bytes;
				if (audioStream->GetLength() > 128 * 1024 * 1024)
					SPRaise("Audio stream too long");

				size_t len = (size_t)audioStream->GetLength();
				bytes.resize(len);

				audioStream->SetPosition(0);
				if (audioStream->Read(bytes.data(), len) < len)
					SPRaise("Failed to read audio data");

				ALuint alFormat;
				switch (audioStream->GetSampleFormat()) {
					case IAudioStream::UnsignedByte:
						switch (audioStream->GetNumChannels()) {
							case 1: alFormat = AL_FORMAT_MONO8; break;
							case 2: alFormat = AL_FORMAT_STEREO8; break;
							default: SPRaise("Unsupported audio format");
						}
						break;
					case IAudioStream::SignedShort:
						switch (audioStream->GetNumChannels()) {
							case 1: alFormat = AL_FORMAT_MONO16; break;
							case 2: alFormat = AL_FORMAT_STEREO16; break;
							default: SPRaise("Unsupported audio format");
						}
						break;
					case IAudioStream::SingleFloat:
						bytes = ConvertFloatBufferToSignedShort(bytes);
						switch (audioStream->GetNumChannels()) {
							case 1: alFormat = AL_FORMAT_MONO16; break;
							case 2: alFormat = AL_FORMAT_STEREO16; break;
							default: SPRaise("Unsupported audio format");
						}
						break;
					default: SPRaise("Unsupported audio format");
				}

				format = alFormat;

				al::qalGenBuffers(1, &handle);
				ALCheckError();
				al::qalBufferData(handle, alFormat, bytes.data(), (ALuint)bytes.size(),
								  audioStream->GetSamplingFrequency());
				ALCheckError();
				int channels = audioStream->GetNumChannels();
				int rate = audioStream->GetSamplingFrequency();
				bool is16 = audioStream->GetSampleFormat() != IAudioStream::UnsignedByte;
				size_t frames = bytes.size() / (channels * (is16 ? 2 : 1));
				duration = (float)frames / (float)rate;

				if (!is16)
					return;

				// RMS level per window, then the maximum over what follows each window.
				const int16_t* samples = reinterpret_cast<const int16_t*>(bytes.data());
				size_t window = (size_t)std::max(rate / kEnvelopeRate, 1);
				for (size_t i = 0; i < frames; i += window) {
					size_t n = std::min(window, frames - i) * channels;
					double sum = 0.0;
					for (size_t j = 0; j < n; j++) {
						double s = samples[i * channels + j] / 32768.0;
						sum += s * s;
					}
					envelope.push_back((float)std::sqrt(sum / (double)n));
				}
				for (size_t i = envelope.size(); i-- > 1;)
					envelope[i - 1] = std::max(envelope[i - 1], envelope[i]);
			}

			float GetDuration() const { return duration; }

			// The loudest RMS level the sound still reaches from `t` seconds on.
			float GetLevelAfter(float t) const {
				if (envelope.empty())
					return 0.25F;
				size_t i = (size_t)(std::max(t, 0.0F) * (float)kEnvelopeRate);
				return i < envelope.size() ? envelope[i] : 0.0F;
			}

			ALuint GetFormat() { return format; }
		};

		class ALDevice::Internal {
		public:
			bool useEAX;
			ALCdevice* alDevice;
			ALCcontext* alContext;

			ALuint reverbFXSlot;
			ALuint reverbFX;

			ALuint obstructionFilter;

			client::GameMap* map;
			Vector3 listenerPos = MakeVector3(0, 0, 0);

			struct ALSrc {
				Internal* internal;
				ALuint handle;
				bool eaxSource;
				bool stereo;
				bool local;
				client::AudioParam param;
				Vector3 pos;
				// Multiplies the gain, for fades.
				float gainScale = 1.0F;
				bool obstructed = false;

				ALSrc(Internal* i) : internal(i) {
					SPADES_MARK_FUNCTION();

					al::qalGenSources(1, &handle);
					ALCheckError();
				}

				~ALSrc() {
					SPADES_MARK_FUNCTION();

					al::qalDeleteSources(1, &handle);
					ALCheckErrorPrecise();
				}

				void Terminate() {
					SPADES_MARK_FUNCTION();

					al::qalSourceStop(handle);
					ALCheckErrorPrecise();
					al::qalSourcei(handle, AL_BUFFER, 0);
					ALCheckError();
				}

				bool IsPlaying() {
					SPADES_MARK_FUNCTION();

					ALint value;
					al::qalGetSourcei(handle, AL_BUFFER, &value);
					ALCheckError();
					if (value == 0)
						return false;

					al::qalGetSourcei(handle, AL_SOURCE_STATE, &value);
					ALCheckError();
					if (value == AL_STOPPED)
						return false;
					return true;
				}

				// must be called
				void SetParam(const client::AudioParam& param) {
					SPADES_MARK_FUNCTION();

					al::qalSourcef(handle, AL_PITCH, param.pitch);
					ALCheckErrorPrecise();
					al::qalSourcef(handle, AL_GAIN, param.volume);
					ALCheckErrorPrecise();
					al::qalSourcef(handle, AL_REFERENCE_DISTANCE, param.referenceDistance);

					UpdateMasterVolume();

					ALCheckError();
					this->param = param;
					gainScale = 1.0F;
				}

				// Sets the gain from `param` and `gainScale`. A stereo source is not
				// spatialized by AL, so its distance attenuation is applied here.
				void ApplyGain() {
					float gain = param.volume * gainScale;
					if (stereo && !local) {
						float dist = (pos - internal->listenerPos).GetLength();
						gain /= std::max(dist / param.referenceDistance, 1.0F);
					}
					al::qalSourcef(handle, AL_GAIN, gain);
				}

				// either Set3D or Set2D must be called
				void Set3D(const Vector3& v, bool local = false) {
					SPADES_MARK_FUNCTION();

					ALfloat pos[] = {v.x, v.y, v.z};
					ALfloat vel[] = {0, 0, 0};
					al::qalSourcefv(handle, AL_POSITION, pos);
					ALCheckErrorPrecise();
					al::qalSourcefv(handle, AL_VELOCITY, vel);
					ALCheckErrorPrecise();
					al::qalSourcei(handle, AL_SOURCE_RELATIVE, local ? AL_TRUE : AL_FALSE);
					ALCheckErrorPrecise();
					al::qalSourcef(handle, AL_ROLLOFF_FACTOR, (local || stereo) ? 0.f : 1.f);
					ALCheckErrorPrecise();
					if (internal->useEAX) {
						al::qalSource3i(handle, AL_AUXILIARY_SEND_FILTER, internal->reverbFXSlot, 0,
										AL_FILTER_NULL);
						ALCheckErrorPrecise();
					}
					eaxSource = true;
					this->local = local;
					this->pos = v;
					ALCheckError();
				}

				void Set2D() {
					SPADES_MARK_FUNCTION();

					ALfloat pos[] = {0, 0, 0};
					ALfloat vel[] = {0, 0, 0};
					al::qalSourcefv(handle, AL_POSITION, pos);
					ALCheckErrorPrecise();
					al::qalSourcefv(handle, AL_VELOCITY, vel);
					ALCheckErrorPrecise();
					al::qalSourcei(handle, AL_SOURCE_RELATIVE, AL_TRUE);
					ALCheckErrorPrecise();
					al::qalSourcef(handle, AL_ROLLOFF_FACTOR, 0.f);
					ALCheckErrorPrecise();
					if (internal->useEAX) {
						al::qalSource3i(handle, AL_AUXILIARY_SEND_FILTER, AL_EFFECTSLOT_NULL, 0,
										AL_FILTER_NULL);
						ALCheckErrorPrecise();
						al::qalSourcei(handle, AL_DIRECT_FILTER, 0);
						ALCheckErrorPrecise();
					}
					ALCheckError();
					eaxSource = false;
					local = true;
					this->pos = MakeVector3(0, 0, 0);
				}

				// Sets the filters from `obstructed`; after Set2D/Set3D, must be called.
				void ApplyFilter() {
					SPADES_MARK_FUNCTION();

					if (!internal->useEAX)
						return;

					ALuint fx = eaxSource ? internal->reverbFXSlot : AL_EFFECTSLOT_NULL;
					ALuint flt = obstructed ? internal->obstructionFilter : AL_FILTER_NULL;
					al::qalSource3i(handle, AL_AUXILIARY_SEND_FILTER, fx, 0, flt);
					ALCheckErrorPrecise();
					al::qalSourcei(handle, AL_DIRECT_FILTER, flt);
					ALCheckError();
				}

				// `offset` is in seconds of the buffer.
				void PlayBufferOneShot(ALuint buffer, float offset) {
					SPADES_MARK_FUNCTION();

					al::qalSourcei(handle, AL_LOOPING, AL_FALSE);
					ALCheckErrorPrecise();
					al::qalSourcei(handle, AL_BUFFER, buffer);
					ALCheckErrorPrecise();
					al::qalSourcef(handle, AL_SEC_OFFSET, offset);
					ALCheckErrorPrecise();

					// Clear any pending errors before alSourcePlay
					al::qalGetError();

					al::qalSourcePlay(handle);

					// Check for errors but don't crash
					ALenum err = al::qalGetError();
					if (err != AL_NO_ERROR) {
						// Just log the error without making additional AL calls to avoid recursion
						SPLog("Warning: alSourcePlay failed with error %d (0x%X) for buffer %u on source %u",
							  (int)err, (unsigned int)err, buffer, handle);
					}
				}
			};

			std::vector<ALSrc*> srcs;
			std::vector<ALSrc*> freeSrcs;

			// The tag given to sounds played now, see `SetPlayTag`.
			int playTag = 0;
			// The emitter of sounds played now, see `SetPlayEmitter`.
			int playEmitter = 0;

			using Clock = std::chrono::steady_clock;
			static float Seconds(Clock::duration d) {
				return std::chrono::duration<float>(d).count();
			}

			enum class VoiceKind { World, Local3D, Local2D };

			// A requested sound. It holds a source only while it is among the most
			// audible ones; otherwise it is virtual and costs nothing to OpenAL.
			struct Voice {
				Handle<ALAudioChunk> chunk;
				Vector3 origin;
				client::AudioParam param;
				VoiceKind kind;
				int tag;
				int emitter;
				Clock::time_point start;
				// Playback time; 0 marks a voice to remove.
				float duration;
				ALSrc* src = nullptr;
				bool fadingIn = false;
				bool fadingOut = false;
				Clock::time_point fadeStart;
				float fadeFrom = 1.0F;
				float score = 0.0F;
				// The corners of the cube around `origin` whose ray from `rayEye` was
				// blocked, as of `rayTime`; obstructed when all are.
				uint8_t blocked = 0;
				// Which half of the corners the next refresh casts.
				bool rayPhase = false;
				Clock::time_point rayTime;
				Vector3 rayEye;
			};
			std::vector<Voice> voices;

			// Voices that may play at once; the remaining sources are spare.
			size_t budget = 0;

			// Long enough to avoid a click, short enough to read as a stop.
			static constexpr float kStopFadeSeconds = 0.05F;
			// Fade-in of a voice that starts partway through its sound.
			static constexpr float kStartFadeSeconds = 0.02F;
			// A source is kept this long past the end, for the mixer's latency.
			static constexpr float kEndMarginSeconds = 0.05F;
			// A virtual voice with less than this left is not worth starting.
			static constexpr float kMinResumeSeconds = 0.25F;
			// World sounds whose loudest remaining level is below this (-66 dBFS) are dropped.
			static constexpr float kCullScore = 0.0005F;
			// A voice must be this much louder (3.5 dB) than the one it steals from.
			static constexpr float kStealMargin = 1.5F;
			static constexpr float kLocalScore = 1.0e9F;
			static constexpr size_t kMaxVoices = 1024;
			// Voices one emitter may hold. A firing gun stacks the tails of its shots;
			// past this, its own quietest tail makes room. The listener's own sounds
			// get more, as they are heard closest, but still a limit.
			static constexpr size_t kMaxEmitterVoices = 8;
			static constexpr size_t kMaxLocalEmitterVoices = 16;
			// Sounds started this close together are one event: the layers of a shot
			// are not taken for tails, and the same sound is merged.
			static constexpr float kEventSeconds = 0.03F;
			// The same sound starting this close to a recent one plays as one voice.
			static constexpr float kMergeDistance = 3.0F;
			// Obstruction rays per frame, shared by the voices that start, first, and
			// the refresh of the playing ones. The 27 rays one voice cost each time
			// made the cost grow with the number of sounds.
			static constexpr int kRayBudget = 64;
			// Corners of the cube around a voice, in two interleaved tetrahedra: a
			// refresh casts one, a start casts both.
			static constexpr uint8_t kAllCorners = 0xFF;
			static constexpr uint8_t kCornerHalves[2] = {0x69, 0x96};
			static constexpr float kCornerOffset = 0.2F;
			// A playing voice is refreshed at most this often.
			static constexpr float kRayPeriod = 0.1F;
			// A result this recent, for a point and a listener this close, is reused.
			static constexpr float kRayReuseSeconds = 0.1F;
			static constexpr float kRayReuseDistance = 0.5F;
			// Rays the starts leave to the refresh, which would otherwise get none
			// under load and leave a voice muffled for its whole life.
			static constexpr int kRefreshReserve = 16;
			// Left for the current frame; reset at the end of `Respatialize`.
			int raysLeft = kRayBudget;

			struct {
				int submitted = 0, culled = 0, deferred = 0, promoted = 0, stolen = 0;
				int merged = 0, capped = 0, rays = 0;
				size_t peakLive = 0, peakVirtual = 0;
				Clock::time_point lastLog;
			} stats;

			// The level at which the loudest remaining part of the voice is heard; a
			// local voice is heard at its own volume.
			float Level(const Voice& v, Clock::time_point now) const {
				float gain = v.param.volume;
				if (v.kind == VoiceKind::World) {
					float ref = v.param.referenceDistance;
					float dist = std::max({(v.origin - listenerPos).GetLength(), ref, 1.0e-3F});
					// OpenAL clamps the attenuated gain to 1.
					gain = std::min(gain * ref / dist, 1.0F);
				}
				return gain * v.chunk->GetLevelAfter(Seconds(now - v.start) * v.param.pitch);
			}

			float Score(const Voice& v, Clock::time_point now) const {
				return v.kind == VoiceKind::World ? Level(v, now) : kLocalScore;
			}

			void Release(Voice& v) {
				if (v.src) {
					v.src->Terminate();
					freeSrcs.push_back(v.src);
					v.src = nullptr;
				}
				v.duration = 0.0F;
			}

			void FadeOut(Voice& v, Clock::time_point now) {
				v.fadingOut = true;
				v.fadingIn = false;
				v.fadeStart = now;
				v.fadeFrom = v.src->gainScale;
			}

			// Casts rays from the listener to the `corners` of the cube around `v`.
			void CastRays(Voice& v, uint8_t corners, Clock::time_point now) {
				for (int i = 0; i < 8; i++) {
					if (!(corners & (1 << i)))
						continue;
					Vector3 p = v.origin + MakeVector3(i & 1 ? kCornerOffset : -kCornerOffset,
													   i & 2 ? kCornerOffset : -kCornerOffset,
													   i & 4 ? kCornerOffset : -kCornerOffset);
					Vector3 d = p - listenerPos;
					float len = d.GetLength();
					IntVector3 hit;
					if (len > 1.0e-3F && map->CastRay(listenerPos, d / len, len, hit))
						v.blocked |= (uint8_t)(1 << i);
					else
						v.blocked &= (uint8_t)~(1 << i);
					raysLeft--;
					stats.rays++;
				}
				v.rayTime = now;
				v.rayEye = listenerPos;
			}

			// The obstruction of world voice `v` as it starts: a recent result for the
			// same spot, else every corner while the budget lasts, else heard clear
			// (the conservative side) and refreshed first.
			void InitObstruction(Voice& v, Clock::time_point now) {
				if (!useEAX || !map) {
					v.blocked = 0;
					return;
				}
				// `v` itself is among them when it resumes.
				for (const Voice& o : voices) {
					if (Seconds(now - o.rayTime) < kRayReuseSeconds &&
						(o.origin - v.origin).GetLength() < kRayReuseDistance &&
						(o.rayEye - listenerPos).GetLength() < kRayReuseDistance) {
						v.blocked = o.blocked;
						v.rayTime = o.rayTime;
						v.rayEye = o.rayEye;
						return;
					}
				}
				if (raysLeft >= 8 + kRefreshReserve) {
					CastRays(v, kAllCorners, now);
				} else {
					v.blocked = 0;
					v.rayTime = Clock::time_point();
				}
			}

			// Spends what the starts left of the budget on the playing world voices,
			// half the corners each: the ones waiting longest first, then the loudest.
			void RefreshObstruction(Clock::time_point now) {
				if (!useEAX || !map)
					return;
				struct Due {
					int wait;
					float score;
					Voice* v;
				};
				std::vector<Due> due;
				for (Voice& v : voices) {
					if (!v.src || v.fadingOut || v.kind != VoiceKind::World)
						continue;
					float periods = std::min(Seconds(now - v.rayTime) / kRayPeriod, 1.0e6F);
					if (periods >= 1.0F)
						due.push_back({(int)periods, Score(v, now), &v});
				}
				std::sort(due.begin(), due.end(), [](const Due& a, const Due& b) {
					return a.wait != b.wait ? a.wait > b.wait : a.score > b.score;
				});
				for (const Due& d : due) {
					Voice& v = *d.v;
					// A voice that started without rays has no corner tested yet.
					bool untested = v.rayTime == Clock::time_point();
					if (raysLeft < (untested ? 8 : 4))
						break;
					if (untested) {
						CastRays(v, kAllCorners, now);
					} else {
						CastRays(v, kCornerHalves[v.rayPhase], now);
						v.rayPhase = !v.rayPhase;
					}
					bool obstructed = v.blocked == kAllCorners;
					if (obstructed != v.src->obstructed) {
						v.src->obstructed = obstructed;
						v.src->ApplyFilter();
					}
				}
			}

			// Forgets what was tested against the previous map.
			void ResetObstruction() {
				for (Voice& v : voices) {
					v.blocked = 0;
					v.rayTime = Clock::time_point();
					if (v.src && v.src->obstructed) {
						v.src->obstructed = false;
						v.src->ApplyFilter();
					}
				}
			}

			void Start(Voice& v, Clock::time_point now) {
				SPADES_MARK_FUNCTION();

				ALSrc* src = freeSrcs.back();
				freeSrcs.pop_back();
				// Owned from now on, so that an AL error below does not lose the source.
				v.src = src;

				float elapsed = Seconds(now - v.start);
				bool late = elapsed > 0.01F;

				src->stereo = v.chunk->GetFormat() == AL_FORMAT_STEREO16;
				src->SetParam(v.param);
				switch (v.kind) {
					case VoiceKind::World: src->Set3D(v.origin); break;
					case VoiceKind::Local3D: src->Set3D(v.origin, true); break;
					case VoiceKind::Local2D: src->Set2D(); break;
				}
				if (late) {
					v.fadingIn = true;
					v.fadeStart = now;
					src->gainScale = 0.0F;
				}
				src->ApplyGain();
				ALCheckError();
				if (v.kind == VoiceKind::World)
					InitObstruction(v, now);
				src->obstructed = v.kind == VoiceKind::World && v.blocked == kAllCorners;
				src->ApplyFilter();
				src->PlayBufferOneShot(v.chunk->GetHandle(), late ? elapsed * v.param.pitch : 0.0F);
			}

			// Gives `v` a source if it deserves one, stealing from the weakest world
			// voice when the budget is full. `v.score` must be up to date.
			bool TryStart(Voice& v, Clock::time_point now) {
				bool local = v.kind != VoiceKind::World;
				size_t live = 0;
				Voice* weakest = nullptr;
				for (Voice& o : voices) {
					if (!o.src || o.fadingOut)
						continue;
					live++;
					if (o.kind != VoiceKind::World)
						continue;
					o.score = Score(o, now);
					if (!weakest || o.score < weakest->score)
						weakest = &o;
				}

				if (!local) {
					if (freeSrcs.empty())
						return false;
					if (live >= budget) {
						if (!weakest || v.score < weakest->score * kStealMargin)
							return false;
						FadeOut(*weakest, now);
						stats.stolen++;
						live--;
					}
				} else if (freeSrcs.empty()) {
					// A local sound never waits: cut a fading voice short, else the weakest,
					// else the oldest local one.
					Voice* victim = nullptr;
					for (Voice& o : voices) {
						if (o.src && o.fadingOut) {
							victim = &o;
							break;
						}
					}
					if (!victim)
						victim = weakest;
					for (Voice& o : voices) {
						if (victim)
							break;
						if (o.src)
							victim = &o;
					}
					if (!victim)
						return false;
					Release(*victim);
					stats.stolen++;
					live--;
				} else if (live >= budget && weakest) {
					FadeOut(*weakest, now);
					stats.stolen++;
					live--;
				}

				Start(v, now);
				stats.peakLive = std::max(stats.peakLive, live + 1);
				return true;
			}

			// Removes the voices that ended, and the virtual ones too short to start.
			void Reap(Clock::time_point now) {
				for (Voice& v : voices) {
					float left = v.duration - Seconds(now - v.start);
					if (v.src ? left <= -kEndMarginSeconds : left < kMinResumeSeconds)
						Release(v);
				}
				voices.erase(std::remove_if(voices.begin(), voices.end(),
											[](const Voice& v) { return v.duration <= 0.0F; }),
							 voices.end());
			}

			// Folds world voice `v` into the same sound started by the same event
			// nearby, if any: uncorrelated levels add as powers.
			bool Merge(const Voice& v, Clock::time_point now) {
				if (v.kind != VoiceKind::World)
					return false;
				// `voices` is in start order.
				for (auto it = voices.rbegin(); it != voices.rend(); ++it) {
					Voice& o = *it;
					if (Seconds(now - o.start) > kEventSeconds)
						break;
					if (o.kind != VoiceKind::World || !(o.chunk == v.chunk) || o.fadingOut ||
						o.duration <= 0.0F || o.tag != v.tag ||
						o.param.referenceDistance != v.param.referenceDistance ||
						o.param.pitch != v.param.pitch ||
						(o.origin - v.origin).GetLength() > kMergeDistance)
						continue;
					o.param.volume = std::hypot(o.param.volume, v.param.volume);
					if (o.src) {
						// The fade, if any, stays in `gainScale`.
						o.src->param.volume = o.param.volume;
						o.src->ApplyGain();
						ALCheckErrorPrecise();
					}
					return true;
				}
				return false;
			}

			// Keeps the emitter of `v` within its limit once `v` is added: its quietest
			// voice stops, sparing the ones of the same event as `v`. Returns false when
			// that is `v` itself.
			bool CapEmitter(const Voice& v, Clock::time_point now) {
				if (v.emitter == 0)
					return true;
				bool local = v.kind != VoiceKind::World;
				size_t count = 0;
				Voice* victim = nullptr;
				bool victimOld = false;
				float victimLevel = 0.0F;
				for (Voice& o : voices) {
					if (o.emitter != v.emitter || (o.kind != VoiceKind::World) != local ||
						o.fadingOut || o.duration <= 0.0F)
						continue;
					count++;
					bool old = Seconds(now - o.start) > kEventSeconds;
					float level = Level(o, now);
					if (!victim || (old && !victimOld) || (old == victimOld && level < victimLevel)) {
						victim = &o;
						victimOld = old;
						victimLevel = level;
					}
				}
				if (count < (local ? kMaxLocalEmitterVoices : kMaxEmitterVoices))
					return true;
				stats.capped++;
				if (victimOld && Level(v, now) <= victimLevel)
					return false;
				if (victim->src)
					FadeOut(*victim, now);
				else
					victim->duration = 0.0F;
				return true;
			}

			void Submit(ALAudioChunk* chunk, const Vector3& origin, const client::AudioParam& param,
						VoiceKind kind) {
				SPADES_MARK_FUNCTION();

				if (!chunk)
					return;

				auto now = Clock::now();
				Reap(now);

				Voice v;
				v.chunk = Handle<ALAudioChunk>(chunk);
				v.origin = origin;
				v.param = param;
				v.kind = kind;
				v.tag = playTag;
				v.emitter = playEmitter;
				v.start = now;
				v.duration = chunk->GetDuration() / std::max(param.pitch, 0.01F);
				v.score = Score(v, now);

				stats.submitted++;
				if (v.score < kCullScore) {
					stats.culled++;
					return;
				}
				if (Merge(v, now)) {
					stats.merged++;
					return;
				}
				// Checked before anything is stopped to make room for `v`.
				if (voices.size() >= kMaxVoices || !CapEmitter(v, now))
					return;
				if (!TryStart(v, now))
					stats.deferred++;
				voices.push_back(std::move(v));
			}

			void StopTagged(int tag) {
				SPADES_MARK_FUNCTION();

				auto now = Clock::now();
				for (Voice& v : voices) {
					if (v.tag != tag || v.fadingOut)
						continue;
					if (v.src)
						FadeOut(v, now);
					else
						v.duration = 0.0F;
				}
			}

			// Stops every fading sound now, for when no frame may come to finish it,
			// and drops the virtual ones, whose positions belong to the old world.
			void FinishFades() {
				for (Voice& v : voices) {
					if (v.fadingOut || !v.src)
						Release(v);
				}
			}

			// Called every frame from `Respatialize`.
			void UpdateVoices(Clock::time_point now) {
				SPADES_MARK_FUNCTION();

				Reap(now);

				std::vector<Voice*> waiting;
				for (Voice& v : voices) {
					if (!v.src) {
						v.score = Score(v, now);
						if (v.score < kCullScore)
							v.duration = 0.0F;
						else
							waiting.push_back(&v);
						continue;
					}
					if (v.fadingOut) {
						float t = Seconds(now - v.fadeStart) / kStopFadeSeconds;
						if (t >= 1.0F) {
							Release(v);
							continue;
						}
						v.src->gainScale = v.fadeFrom * (1.0F - t);
					} else if (v.fadingIn) {
						float t = Seconds(now - v.fadeStart) / kStartFadeSeconds;
						if (t >= 1.0F)
							v.fadingIn = false;
						v.src->gainScale = std::min(t, 1.0F);
					} else if (!(v.src->stereo && v.kind == VoiceKind::World)) {
						// A stereo world voice is attenuated here, as the listener moves.
						continue;
					}
					v.src->ApplyGain();
					ALCheckErrorPrecise();
				}

				// Loudest first; once one fails, the quieter ones would too.
				std::sort(waiting.begin(), waiting.end(),
						  [](const Voice* a, const Voice* b) { return a->score > b->score; });
				stats.peakVirtual = std::max(stats.peakVirtual, waiting.size());
				for (Voice* v : waiting) {
					if (!TryStart(*v, now))
						break;
					stats.promoted++;
				}

				// Reset even when not logged, so that the counters cannot overflow.
				float logSeconds = Seconds(now - stats.lastLog);
				if (logSeconds >= 1.0F) {
					if (s_voiceStats)
						SPLog("voices: %d submitted, %d culled, %d merged, %d capped, "
							  "%d deferred, %d promoted, %d stolen, peak %d live / %d virtual, "
							  "%d rays/s",
							  stats.submitted, stats.culled, stats.merged, stats.capped,
							  stats.deferred, stats.promoted, stats.stolen, (int)stats.peakLive,
							  (int)stats.peakVirtual, (int)((float)stats.rays / logSeconds));
					stats = {};
					stats.lastLog = now;
				}
			}

			// reverb simulator
			int roomHistoryPos;
			std::vector<float> roomHistory;
			std::vector<float> roomFeedbackHistory;

			// Each upload costs 22 parameters and a copy of the effect into the slot,
			// so it happens at most this often, and only for an audible change.
			static constexpr float kReverbPeriod = 0.1F;
			bool reverbSet = false;
			EFXEAXREVERBPROPERTIES reverbProp;
			Clock::time_point reverbTime;

			// Compares the fields `Respatialize` computes; the others are the preset's.
			// 5% is about 0.4 dB of gain; the floor ignores changes in inaudible gains.
			static bool ReverbDiffers(const EFXEAXREVERBPROPERTIES& a,
									  const EFXEAXREVERBPROPERTIES& b) {
				auto differs = [](float x, float y) {
					return std::fabs(x - y) > 0.05F * std::max(std::fabs(x), std::fabs(y)) + 1.0e-3F;
				};
				return differs(a.flGain, b.flGain) || differs(a.flDecayTime, b.flDecayTime) ||
					   differs(a.flLateReverbDelay, b.flLateReverbDelay) ||
					   differs(a.flReflectionsDelay, b.flReflectionsDelay) ||
					   differs(a.flLateReverbGain, b.flLateReverbGain) ||
					   differs(a.flReflectionsGain, b.flReflectionsGain);
			}

			// Holds back this frame's changes until the end of the scope, so that the
			// mixer takes them together, also when an AL error is raised.
			// alcSuspendContext is not used: some implementations stop rendering.
			struct DeferredUpdates {
				DeferredUpdates() {
					if (al::qalDeferUpdatesSOFT)
						al::qalDeferUpdatesSOFT();
				}
				~DeferredUpdates() {
					if (al::qalProcessUpdatesSOFT)
						al::qalProcessUpdatesSOFT();
				}
				DeferredUpdates(const DeferredUpdates&) = delete;
				DeferredUpdates& operator=(const DeferredUpdates&) = delete;
			};

			void updateEFXReverb(LPEFXEAXREVERBPROPERTIES reverb) {
				SPADES_MARK_FUNCTION_DEBUG();

				al::qalEffectf(reverbFX, AL_EAXREVERB_DENSITY, reverb->flDensity);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_DIFFUSION, reverb->flDiffusion);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_GAIN, reverb->flGain);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_GAINHF, reverb->flGainHF);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_GAINLF, reverb->flGainLF);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_DECAY_TIME, reverb->flDecayTime);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_DECAY_HFRATIO, reverb->flDecayHFRatio);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_DECAY_LFRATIO, reverb->flDecayLFRatio);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_REFLECTIONS_GAIN, reverb->flReflectionsGain);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_REFLECTIONS_DELAY,
							   reverb->flReflectionsDelay);
				ALCheckErrorPrecise();
				al::qalEffectfv(reverbFX, AL_EAXREVERB_REFLECTIONS_PAN, reverb->flReflectionsPan);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_LATE_REVERB_GAIN, reverb->flLateReverbGain);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_LATE_REVERB_DELAY, reverb->flLateReverbDelay);
				ALCheckErrorPrecise();
				al::qalEffectfv(reverbFX, AL_EAXREVERB_LATE_REVERB_PAN, reverb->flLateReverbPan);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_ECHO_TIME, reverb->flEchoTime);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_ECHO_DEPTH, reverb->flEchoDepth);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_MODULATION_TIME, reverb->flModulationTime);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_MODULATION_DEPTH, reverb->flModulationDepth);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_AIR_ABSORPTION_GAINHF,
							   reverb->flAirAbsorptionGainHF);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_HFREFERENCE, reverb->flHFReference);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_LFREFERENCE, reverb->flLFReference);
				ALCheckErrorPrecise();
				al::qalEffectf(reverbFX, AL_EAXREVERB_ROOM_ROLLOFF_FACTOR,
							   reverb->flRoomRolloffFactor);
				ALCheckErrorPrecise();
				al::qalEffecti(reverbFX, AL_EAXREVERB_DECAY_HFLIMIT, reverb->iDecayHFLimit);
				ALCheckErrorPrecise();
			}

			Internal() {
				SPADES_MARK_FUNCTION();
				const char *alExt, *alcExt, *dev;

				dev = s_openalDevice.CString();
				if (!strcmp(dev, "default") || !strcmp(dev, ""))
					dev = NULL;
				SPLog("OpenAL opening device: %s", dev ? dev : "default");
				alDevice = al::qalcOpenDevice(dev);

				if (UNLIKELY(!alDevice)) {
					SPLog("Failed to open device: %s", dev ? dev : "default");
					if ((alcExt = al::qalcGetString(NULL, ALC_EXTENSIONS))) {
						std::vector<std::string> strs = Split(alcExt, " ");
						SPLog("OpenAL ALC Extensions (NULL):");
						for (size_t i = 0; i < strs.size(); i++)
							SPLog("	 %s", strs[i].c_str());
					}

					SPRaise("Failed to open OpenAL device.");
				}

				if ((alcExt = al::qalcGetString(alDevice, ALC_EXTENSIONS))) {
					std::vector<std::string> strs = Split(alcExt, " ");
					SPLog("OpenAL ALC Extensions:");
					for (size_t i = 0; i < strs.size(); i++)
						SPLog("	 %s", strs[i].c_str());
				}

				alContext = al::qalcCreateContext(alDevice, NULL);
				if (UNLIKELY(!alContext)) {
					al::qalcCloseDevice(alDevice);
					SPRaise("Failed to create OpenAL context.");
				}
				al::qalcMakeContextCurrent(alContext);

				SPLog("OpenAL Info:");
				SPLog("	 Vendor: %s", al::qalGetString(AL_VENDOR));
				SPLog("	 Version: %s", al::qalGetString(AL_VERSION));
				SPLog("	 Renderer: %s", al::qalGetString(AL_RENDERER));
#ifdef OPENAL_SOFT
				SPLog("	 Using OpenAL Soft (built-in)");
#else
				SPLog("	 Using system OpenAL");
#endif

				if ((alExt = al::qalGetString(AL_EXTENSIONS))) {
					std::vector<std::string> strs = Split(alExt, " ");
					SPLog("OpenAL Extensions:");
					for (size_t i = 0; i < strs.size(); i++)
						SPLog("	 %s", strs[i].c_str());
				}

				map = NULL;
				roomHistoryPos = 0;

				if (s_eax) {
					try {
						al::InitEAX();
						useEAX = true;
						SPLog("EAX enabled");
					} catch (const std::exception& ex) {
						useEAX = false;
						s_eax = 0;
						SPLog("Failed to initialize EAX: \n%s", ex.what());
					}
				} else {
					SPLog("EAX is disabled by configuration (s_eax)");
					useEAX = false;
				}

				if (al::InitDeferredUpdates())
					SPLog("AL_SOFT_deferred_updates enabled");
				else
					SPLog("AL_SOFT_deferred_updates unavailable, frame updates not batched");
				stats.lastLog = Clock::now();

				// somehow Apple OpenAL reports an error whose source is unknown...
				// so we clear that now
				while (al::qalGetError() != AL_NO_ERROR)
					;

				ALCheckError();

				int numSrcs = std::max((int)s_maxPolyphonics, 4);
				for (int i = 0; i < numSrcs; i++)
					srcs.push_back(new ALSrc(this));
				freeSrcs = srcs;
				// The sources kept out of the budget carry the fade of a stolen voice
				// while its replacement already plays.
				budget = (size_t)(numSrcs - Clamp(numSrcs / 8, 1, 8));

				SPLog("%d source(s) initialized, %d voice(s) budgeted", numSrcs, (int)budget);

				al::qalDistanceModel(AL_INVERSE_DISTANCE_CLAMPED);
				ALCheckErrorPrecise();

				// initialize EAX
				if (useEAX) {
					al::qalGenAuxiliaryEffectSlots(1, &reverbFXSlot);
					ALCheckError();
					al::qalGenEffects(1, &reverbFX);
					ALCheckError();

					al::qalEffecti(reverbFX, AL_EFFECT_TYPE, AL_EFFECT_EAXREVERB);
					ALCheckError();

					EFXEAXREVERBPROPERTIES prop = EFX_REVERB_PRESET_MOUNTAINS;
					updateEFXReverb(&prop);

					al::qalAuxiliaryEffectSloti(reverbFXSlot, AL_EFFECTSLOT_EFFECT, reverbFX);
					ALCheckError();

					al::qalGenFilters(1, &obstructionFilter);
					ALCheckErrorPrecise();
					al::qalFilteri(obstructionFilter, AL_FILTER_TYPE, AL_FILTER_LOWPASS);
					ALCheckErrorPrecise();
					al::qalFilterf(obstructionFilter, AL_LOWPASS_GAIN, 1.0F);
					ALCheckErrorPrecise();
					al::qalFilterf(obstructionFilter, AL_LOWPASS_GAINHF, 0.1F);
					ALCheckErrorPrecise();

					for (int i = 0; i < 128; i++) {
						roomHistory.push_back(20000.0F);
						roomFeedbackHistory.push_back(0.0F);
					}
				}
			}
			~Internal() {
				SPADES_MARK_FUNCTION();

				for (size_t i = 0; i < srcs.size(); i++)
					delete srcs[i];
			}

			void Play(ALAudioChunk* chunk, const Vector3& origin, const client::AudioParam& param) {
				Submit(chunk, origin, param, VoiceKind::World);
			}
			void PlayLocal(ALAudioChunk* chunk, const Vector3& origin,
						   const client::AudioParam& param) {
				Submit(chunk, origin, param, VoiceKind::Local3D);
			}
			void PlayLocal(ALAudioChunk* chunk, const client::AudioParam& param) {
				Submit(chunk, MakeVector3(0, 0, 0), param, VoiceKind::Local2D);
			}

			void Respatialize(const Vector3& eye, const Vector3& front, const Vector3& up) {
				SPADES_MARK_FUNCTION();

				DeferredUpdates batch;
				// The budget of the next frame starts as this one ends, for the sounds
				// played meanwhile, also when an AL error is raised.
				struct RayBudget {
					int& left;
					~RayBudget() { left = kRayBudget; }
				} rayBudget{raysLeft};
				auto now = Clock::now();

				float pos[] = {eye.x, eye.y, eye.z};
				float vel[] = {0, 0, 0};
				float orient[] = {front.x, front.y, front.z, up.x, up.y, up.z};

				al::qalListenerfv(AL_POSITION, pos);
				ALCheckError();
				al::qalListenerfv(AL_VELOCITY, vel);
				ALCheckError();
				al::qalListenerfv(AL_ORIENTATION, orient);
				ALCheckError();

				listenerPos = eye;
				UpdateVoices(now);

				// do reverb simulation
				if (useEAX) {
					float maxDistance = 40.0F;
					float reflections = 0.0F;
					float roomVolume = 1.0F;
					float roomArea = 1.0F;
					float roomSize = 10.0F;
					float feedbackness = 0.0F;

					if (map) {
						// do raycast
						Vector3 rayFrom = eye;
						Vector3 rayTo;

						for (int rays = 0; rays < 4; rays++) {
							rayTo = RandomUnitVector();

							IntVector3 hitPos;
							if (map->CastRay(rayFrom, rayTo, maxDistance, hitPos)) {
								roomHistory[roomHistoryPos] =
								  (MakeVector3(hitPos) - rayFrom).GetLength();
								roomFeedbackHistory[roomHistoryPos] =
								  map->CastRay(rayFrom, -rayTo, maxDistance, hitPos) ? 1.0F : 0.0F;
							} else {
								roomHistory[roomHistoryPos] = maxDistance * 2.0F;
							}

							roomHistoryPos++;
							if (roomHistoryPos == (int)roomHistory.size())
								roomHistoryPos = 0;
						}

						// monte-carlo integration
						unsigned int rayHitCount = 0;
						roomVolume = 0.0F;
						roomArea = 0.0F;
						roomSize = 0.0F;
						feedbackness = 0.0F;
						for (size_t i = 0; i < roomHistory.size(); i++) {
							float dist = roomHistory[i];
							if (dist < maxDistance) {
								rayHitCount++;
								roomVolume += dist * dist;
								roomArea += dist;
								roomSize += dist;
							}

							feedbackness += roomFeedbackHistory[i];
						}

						if (rayHitCount > roomHistory.size() / 4) {
							roomVolume /= (float)rayHitCount;
							roomVolume *= 4.0F / 3.0F * kPi;
							roomArea /= (float)rayHitCount;
							roomArea *= 4.0F * kPi;
							roomSize /= (float)rayHitCount;
							reflections = (float)rayHitCount / (float)roomHistory.size();
						} else {
							roomVolume = 8.0F;
							reflections = 0.2F;
							roomArea = 100.0F;
							roomSize = 100.0F;
						}

						feedbackness /= (float)roomHistory.size();
					}

					// printf("room size: %f, ref: %f, fb: %f\n", roomSize, reflections,
					// feedbackness);

					EFXEAXREVERBPROPERTIES prop = EFX_REVERB_PRESET_ROOM;
					prop.flDecayTime = 0.161F * roomVolume / roomArea / 0.4F;
					prop.flGain = reflections * 0.8F;
					if (prop.flDecayTime > AL_EAXREVERB_MAX_DECAY_TIME)
						prop.flDecayTime = AL_EAXREVERB_MAX_DECAY_TIME;
					if (prop.flDecayTime < AL_EAXREVERB_MIN_DECAY_TIME)
						prop.flDecayTime = AL_EAXREVERB_MIN_DECAY_TIME;
					prop.flLateReverbDelay = roomSize / 324.0F;
					if (prop.flLateReverbDelay > AL_EAXREVERB_MAX_LATE_REVERB_DELAY)
						prop.flLateReverbDelay = AL_EAXREVERB_MAX_LATE_REVERB_DELAY;
					prop.flReflectionsDelay = roomSize / 324.0F;
					if (prop.flReflectionsDelay > AL_EAXREVERB_MAX_REFLECTIONS_DELAY)
						prop.flReflectionsDelay = AL_EAXREVERB_MAX_REFLECTIONS_DELAY;
					prop.flLateReverbGain = reflections * reflections * reflections * reflections *
											feedbackness * feedbackness * feedbackness * 0.34F;
					prop.flReflectionsGain = reflections * 0.25F;

					// printf("late: %f, ref: %f\n", prop.flLateReverbGain, prop.flReflectionsGain);

					if (!reverbSet || (Seconds(now - reverbTime) >= kReverbPeriod &&
									   ReverbDiffers(prop, reverbProp))) {
						updateEFXReverb(&prop);
						al::qalAuxiliaryEffectSloti(reverbFXSlot, AL_EFFECTSLOT_EFFECT, reverbFX);
						ALCheckError();
						reverbSet = true;
						reverbProp = prop;
						reverbTime = now;
					}
				}

				RefreshObstruction(now);
			}
		};

		ALDevice::ALDevice() {
			SPADES_MARK_FUNCTION();

			try {
				al::Link();
			} catch (...) {
				throw;
			}
			d = new Internal();
		}

		std::vector<std::string> ALDevice::DeviceList() {
			std::vector<std::string> devs;
			const ALCchar* ext = al::qalcGetString(NULL, ALC_ALL_DEVICES_SPECIFIER);
			if (!ext || *ext == '\0')
				ext = al::qalcGetString(NULL, ALC_DEVICE_SPECIFIER);
			while (ext && *ext) {
				devs.push_back(ext);
				ext += std::strlen(ext) + 1;
			}

			return devs;
		}

		bool ALDevice::TryLoad() {
			try {
				al::Link();
				return true;
			} catch (...) {
				return false;
			}
		}

		ALDevice::~ALDevice() {
			SPADES_MARK_FUNCTION();

			// TODO: Fix memory leak!

			delete d;
		}
		ALAudioChunk* ALDevice::CreateChunk(const char* name) {
			SPADES_MARK_FUNCTION();

			IAudioStream* as = OpenAudioStream(name);

			try {
				ALAudioChunk* ch = new ALAudioChunk(as);
				delete as;
				return ch;
			} catch (...) {
				delete as;
				throw;
			}
		}

		client::IAudioChunk* ALDevice::RegisterSound(const char* name) {
			SPADES_MARK_FUNCTION();

			std::map<std::string, ALAudioChunk*>::iterator it = chunks.find(name);
			if (it == chunks.end()) {
				ALAudioChunk* c = CreateChunk(name);
				chunks[name] = c;
				// release audiochunk later (to eliminate memory leak)
				return c;
			}
			it->second->AddRef();
			return it->second;
		}

		void ALDevice::ClearCache() {
			SPADES_MARK_FUNCTION();

			for (const auto& chunk : chunks)
				chunk.second->Release();

			chunks.clear();
		}

		void ALDevice::Play(client::IAudioChunk* chunk, const spades::Vector3& origin,
							const client::AudioParam& param) {
			SPADES_MARK_FUNCTION();

			d->Play(static_cast<ALAudioChunk*>(chunk), origin, param);
		}
		void ALDevice::PlayLocal(client::IAudioChunk* chunk, const spades::Vector3& origin,
								 const client::AudioParam& param) {
			SPADES_MARK_FUNCTION();

			d->PlayLocal(static_cast<ALAudioChunk*>(chunk),
						 MakeVector3(origin.x, origin.y, -origin.z), param);
		}

		void ALDevice::PlayLocal(client::IAudioChunk* chunk, const client::AudioParam& param) {
			SPADES_MARK_FUNCTION();

			d->PlayLocal(static_cast<ALAudioChunk*>(chunk), param);
		}

		void ALDevice::SetPlayTag(int tag) { d->playTag = tag; }

		void ALDevice::SetPlayEmitter(int emitter) { d->playEmitter = emitter; }
		int ALDevice::GetPlayEmitter() { return d->playEmitter; }

		void ALDevice::StopTagged(int tag) {
			SPADES_MARK_FUNCTION();

			// 0 is every untagged sound, never one group to stop.
			if (tag != 0)
				d->StopTagged(tag);
		}

		void ALDevice::Respatialize(const spades::Vector3& eye, const spades::Vector3& front,
									const spades::Vector3& up) {
			SPADES_MARK_FUNCTION();

			d->Respatialize(eye, front, up);
		}

		void ALDevice::SetGameMap(client::GameMap* mp) {
			SPADES_MARK_FUNCTION_DEBUG();
			// Frames, which advance fades, may pause while the world changes.
			d->FinishFades();
			client::GameMap* oldMap = d->map;
			d->map = mp;
			if (mp)
				mp->AddRef();
			if (oldMap)
				oldMap->Release();
			d->ResetObstruction();
		}
	} // namespace audio
} // namespace spades
