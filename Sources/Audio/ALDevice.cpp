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
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <utility>
#include <vector>

#include "ALDevice.h"
#include "ALFuncs.h"
#include "VoiceManager.h"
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
			SoundEnvelope envelope;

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
				// The levels are read from 16-bit samples only.
				bool is16 = audioStream->GetSampleFormat() != IAudioStream::UnsignedByte;
				int channels = audioStream->GetNumChannels();
				envelope = SoundEnvelope(
				  is16 ? reinterpret_cast<const int16_t*>(bytes.data()) : nullptr,
				  bytes.size() / (channels * (is16 ? 2 : 1)), channels,
				  audioStream->GetSamplingFrequency());
			}

			const SoundEnvelope& GetEnvelope() const { return envelope; }

			ALuint GetFormat() { return format; }
		};

		class ALDevice::Internal final : IVoiceOutput {
		public:
			bool useEAX;
			ALCdevice* alDevice;
			ALCcontext* alContext;

			ALuint reverbFXSlot;
			ALuint reverbFX;

			// What full obstruction leaves of a sound (-3 dB), and of its highs (-20 dB more).
			static constexpr float kObstructionGain = 0.7F;
			static constexpr float kObstructionGainHF = 0.1F;
			// Of the highs, in units of OpenAL's 0.05 dB per block: 5 dB at 100 blocks.
			static constexpr float kAirAbsorption = 1.0F;

			client::GameMap* map;

			struct ALSrc {
				Internal* internal;
				ALuint handle;
				bool eaxSource;
				bool stereo;
				bool local;
				client::AudioParam param;
				Vector3 origin;
				// Before the distance attenuation of a stereo source, see `ApplyGain`.
				float gain = 1.0F;
				// Playing a voice.
				bool active = false;
				// The low-pass of this source's obstruction; 0 without EFX.
				ALuint filter = 0;

				ALSrc(Internal* i) : internal(i) {
					SPADES_MARK_FUNCTION();

					al::qalGenSources(1, &handle);
					ALCheckError();
					if (internal->useEAX) {
						al::qalGenFilters(1, &filter);
						ALCheckErrorPrecise();
						al::qalFilteri(filter, AL_FILTER_TYPE, AL_FILTER_LOWPASS);
						ALCheckErrorPrecise();
					}
				}

				~ALSrc() {
					SPADES_MARK_FUNCTION();

					al::qalDeleteSources(1, &handle);
					ALCheckErrorPrecise();
					if (filter) {
						al::qalDeleteFilters(1, &filter);
						ALCheckErrorPrecise();
					}
				}

				void Terminate() {
					SPADES_MARK_FUNCTION();

					al::qalSourceStop(handle);
					ALCheckErrorPrecise();
					al::qalSourcei(handle, AL_BUFFER, 0);
					ALCheckError();
					active = false;
				}

				// must be called
				void SetParam(const client::AudioParam& param) {
					SPADES_MARK_FUNCTION();

					al::qalSourcef(handle, AL_PITCH, param.pitch);
					ALCheckErrorPrecise();
					al::qalSourcef(handle, AL_REFERENCE_DISTANCE, param.referenceDistance);

					UpdateMasterVolume();

					ALCheckError();
					this->param = param;
				}

				// A stereo source is not spatialized by AL, so the distance attenuation
				// of one in the world is applied here, and follows the listener.
				bool FollowsListener() const { return stereo && !local; }

				// After SetParam and Set2D/Set3D.
				void ApplyGain() {
					float g = gain;
					if (FollowsListener()) {
						float dist = (origin - internal->voices->GetListener()).GetLength();
						g /= std::max(dist / param.referenceDistance, 1.0F);
					}
					al::qalSourcef(handle, AL_GAIN, g);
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
						// The air takes the highs of a far sound, which tells how far it is.
						al::qalSourcef(handle, AL_AIR_ABSORPTION_FACTOR,
									   local ? 0.0F : kAirAbsorption);
						ALCheckErrorPrecise();
					}
					eaxSource = true;
					this->local = local;
					origin = v;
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
						al::qalSourcef(handle, AL_AIR_ABSORPTION_FACTOR, 0.0F);
						ALCheckErrorPrecise();
					}
					ALCheckError();
					eaxSource = false;
					local = true;
					origin = MakeVector3(0, 0, 0);
				}

				// Moves a source placed by Set3D.
				void SetOrigin(const Vector3& v) {
					ALfloat pos[] = {v.x, v.y, v.z};
					al::qalSourcefv(handle, AL_POSITION, pos);
					ALCheckErrorPrecise();
					origin = v;
				}

				// after calling Set2D/Set3D, must be called
				// `obstruction` goes from 0, heard clear, to 1, fully hidden.
				void ApplyFilter(float obstruction) {
					SPADES_MARK_FUNCTION();

					if (!internal->useEAX)
						return;

					ALuint fx = AL_EFFECTSLOT_NULL;
					ALuint flt = AL_FILTER_NULL;

					if (obstruction > 0.0F) {
						// In dB, from nothing to the whole of kObstructionGain/GainHF.
						al::qalFilterf(filter, AL_LOWPASS_GAIN,
									   std::pow(kObstructionGain, obstruction));
						ALCheckErrorPrecise();
						al::qalFilterf(filter, AL_LOWPASS_GAINHF,
									   std::pow(kObstructionGainHF, obstruction));
						ALCheckErrorPrecise();
						// A source copies the filter it is given: set again below.
						flt = filter;
					}
					if (eaxSource)
						fx = internal->reverbFXSlot;

					// Obstruction, not occlusion: what hides the source dulls the direct
					// path, while the sound still reaches the room around it.
					al::qalSource3i(handle, AL_AUXILIARY_SEND_FILTER, fx, 0, AL_FILTER_NULL);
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
			std::unique_ptr<VoiceManager> voices;

			// The tag given to sounds played now, see `SetPlayTag`.
			int playTag = 0;
			// The emitter of sounds played now, see `SetPlayEmitter`.
			int playEmitter = 0;

			using Clock = VoiceManager::Clock;

			// IVoiceOutput
			void StartSource(int source, const VoiceRequest& request, float offset, float gain,
							 float obstruction) override {
				SPADES_MARK_FUNCTION();

				ALSrc* src = srcs[source];
				ALAudioChunk* chunk = static_cast<ALAudioChunk*>(request.chunk.GetPointerOrNull());

				src->active = true;
				src->stereo = chunk->GetFormat() == AL_FORMAT_STEREO16;
				src->SetParam(request.param);
				switch (request.kind) {
					case VoiceKind::World: src->Set3D(request.origin); break;
					case VoiceKind::Local3D: src->Set3D(request.origin, true); break;
					case VoiceKind::Local2D: src->Set2D(); break;
				}
				src->gain = gain;
				src->ApplyGain();
				ALCheckError();
				src->ApplyFilter(obstruction);
				src->PlayBufferOneShot(chunk->GetHandle(), offset);
			}
			void StopSource(int source) override { srcs[source]->Terminate(); }
			void SetSourceGain(int source, float gain) override {
				srcs[source]->gain = gain;
				srcs[source]->ApplyGain();
				ALCheckErrorPrecise();
			}
			void SetSourceOrigin(int source, const Vector3& origin) override {
				srcs[source]->SetOrigin(origin);
			}
			void SetSourceObstruction(int source, float obstruction) override {
				srcs[source]->ApplyFilter(obstruction);
			}
			bool CanObstruct() override { return useEAX && map; }
			bool IsBlocked(const Vector3& from, const Vector3& to) override {
				Vector3 d = to - from;
				float len = d.GetLength();
				IntVector3 hit;
				return len > 1.0e-3F && map->CastRay(from, d / len, len, hit);
			}

			void Submit(ALAudioChunk* chunk, const Vector3& origin, const client::AudioParam& param,
						VoiceKind kind) {
				SPADES_MARK_FUNCTION();

				if (!chunk)
					return;
				VoiceRequest request;
				request.chunk = Handle<client::IAudioChunk>(chunk);
				request.envelope = &chunk->GetEnvelope();
				request.origin = origin;
				request.param = param;
				request.kind = kind;
				request.tag = playTag;
				request.emitter = playEmitter;
				voices->Submit(request, Clock::now());
			}

			Clock::time_point statsTime = Clock::now();

			// Taken even when not logged, so that the counters cannot overflow.
			void LogVoiceStats(Clock::time_point now) {
				float seconds = Seconds(now - statsTime);
				if (seconds < 1.0F)
					return;
				statsTime = now;
				VoiceManager::Stats s = voices->TakeStats();
				if (s_voiceStats)
					SPLog("voices: %d submitted, %d culled, %d merged, %d capped, %d dropped, "
						  "%d deferred, %d promoted, %d stolen, %d live, %d waiting, %d rays/s",
						  s.submitted, s.culled, s.merged, s.capped, s.dropped, s.deferred,
						  s.promoted, s.stolen, s.live, s.waiting, (int)((float)s.rays / seconds));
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

				// somehow Apple OpenAL reports an error whose source is unknown...
				// so we clear that now
				while (al::qalGetError() != AL_NO_ERROR)
					;

				ALCheckError();

				int numSrcs = std::max((int)s_maxPolyphonics, 4);
				for (int i = 0; i < numSrcs; i++)
					srcs.push_back(new ALSrc(this));
				voices.reset(new VoiceManager(*this, numSrcs));

				SPLog("%d source(s) initialized, %d voice(s) budgeted", numSrcs,
					  (int)voices->GetBudget());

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

				voices->Update(eye, now);
				for (ALSrc* src : srcs) {
					if (src->active && src->FollowsListener())
						src->ApplyGain();
				}
				ALCheckErrorPrecise();
				LogVoiceStats(now);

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

		int ALDevice::SetPlayEmitter(int emitter) { return std::exchange(d->playEmitter, emitter); }

		void ALDevice::SetEmitterPosition(int emitter, const Vector3& position) {
			d->voices->MoveEmitter(emitter, position);
		}

		void ALDevice::StopTagged(int tag) {
			SPADES_MARK_FUNCTION();

			// 0 is every untagged sound, never one group to stop.
			if (tag != 0)
				d->voices->StopTagged(tag, Internal::Clock::now());
		}

		void ALDevice::Respatialize(const spades::Vector3& eye, const spades::Vector3& front,
									const spades::Vector3& up) {
			SPADES_MARK_FUNCTION();

			d->Respatialize(eye, front, up);
		}

		void ALDevice::SetGameMap(client::GameMap* mp) {
			SPADES_MARK_FUNCTION_DEBUG();
			// Frames, which advance fades, may pause while the world changes.
			d->voices->LeaveWorld();
			client::GameMap* oldMap = d->map;
			d->map = mp;
			if (mp)
				mp->AddRef();
			if (oldMap)
				oldMap->Release();
			d->voices->ResetObstruction();
		}
	} // namespace audio
} // namespace spades
