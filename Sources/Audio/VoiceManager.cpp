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

#include <algorithm>
#include <climits>
#include <cmath>

#include "VoiceManager.h"

namespace spades {
	namespace audio {
		namespace {
			using Clock = VoiceManager::Clock;

			// Levels per second of a `SoundEnvelope`.
			constexpr int kEnvelopeRate = 50;
			// The level of a sound whose samples were not given.
			constexpr float kUnknownLevel = 0.25F;

			// --- Which voices play

			// World sounds whose loudest remaining level is below this (-66 dBFS) are dropped.
			constexpr float kCullScore = 0.0005F;
			// A voice must be this much louder (3.5 dB) than the one it steals from.
			constexpr float kStealMargin = 1.5F;
			// What the low-pass of a fully obstructed voice leaves of its loudness (-6 dB).
			constexpr float kObstructedScore = 0.5F;
			// A local voice outranks every world one.
			constexpr float kLocalScore = 1.0e9F;
			constexpr std::size_t kMaxVoices = 1024;
			// A virtual voice with less than this left is not worth starting.
			constexpr float kMinResumeSeconds = 0.25F;
			// A source is kept this long past the end, for the mixer's latency.
			constexpr float kEndMarginSeconds = 0.05F;

			// --- Fades

			// Long enough to avoid a click, short enough to read as a stop.
			constexpr float kStopFadeSeconds = 0.05F;
			// Fade-in of a voice that starts partway through its sound.
			constexpr float kStartFadeSeconds = 0.02F;
			// A voice starting this long after its sound did starts partway through it.
			constexpr float kLateSeconds = 0.01F;

			// --- Emitters and events

			// Voices one emitter may hold. A firing gun stacks the tails of its shots;
			// past this, its own quietest tail makes room. The listener's own sounds
			// get more, as they are heard closest, but still a limit.
			constexpr std::size_t kMaxEmitterVoices = 8;
			constexpr std::size_t kMaxLocalEmitterVoices = 16;
			// Sounds started this close together are one event: the layers of a shot
			// are not taken for tails, and the same sound is merged.
			constexpr float kEventSeconds = 0.03F;
			// The same sound starting this close to a recent one plays as one voice.
			constexpr float kMergeDistance = 3.0F;
			// A sound played this close to its emitter follows it: the shot of a player
			// does, what their bullet hits does not.
			constexpr float kAttachDistance = 4.0F;

			// --- Obstruction

			// Rays per frame, shared by the voices that start, first, and the refresh
			// of the playing ones, so that the cost does not grow with the sounds.
			constexpr int kRayBudget = 64;
			// Rays the starts leave to the refresh, which would otherwise get none
			// under load and leave a voice muffled for its whole life.
			constexpr int kRefreshReserve = 16;
			// Corners of the cube around a voice, in two interleaved tetrahedra: a
			// refresh casts one, a start casts both. The cube is about as wide as a
			// player, so that a sound is hidden little by little as it passes an edge.
			constexpr int kCorners = 8;
			constexpr std::uint8_t kAllCorners = 0xFF;
			constexpr std::uint8_t kCornerHalves[2] = {0x69, 0x96};
			constexpr float kCornerOffset = 0.45F;

			float Obstruction(std::uint8_t blocked) {
				int count = 0;
				for (int i = 0; i < kCorners; i++)
					count += (blocked >> i) & 1;
				return (float)count / (float)kCorners;
			}
			// How long a result stands: a playing voice is refreshed at most this often,
			// and a voice starting within `kRayReuseDistance` of it takes it as its own.
			constexpr float kRayPeriod = 0.1F;
			constexpr float kRayReuseDistance = 0.5F;
		} // namespace

		namespace {
			// One second-order section of the loudness weighting.
			struct Biquad {
				double b0, b1, b2, a1, a2;
				double z1 = 0.0, z2 = 0.0;

				double operator()(double x) {
					double y = b0 * x + z1;
					z1 = b1 * x - a1 * y + z2;
					z2 = b2 * x - a2 * y;
					return y;
				}
			};

			// The K weighting of ITU-R BS.1770, as the ear hears loudness: the lows
			// count for less, the highs for 4 dB more.
			struct Weighting {
				Biquad shelf, highPass;

				explicit Weighting(double rate) {
					const double pi = 3.14159265358979323846;
					// A sound sampled too low to hold the shelf is not lifted.
					shelf = {1.0, 0.0, 0.0, 0.0, 0.0};
					if (rate >= 8000.0) {
						double k = std::tan(pi * 1681.97 / rate), q = 0.70718;
						double vh = std::pow(10.0, 3.99984 / 20.0), vb = std::pow(vh, 0.49967);
						double a0 = 1.0 + k / q + k * k;
						shelf = {(vh + vb * k / q + k * k) / a0, 2.0 * (k * k - vh) / a0,
								 (vh - vb * k / q + k * k) / a0, 2.0 * (k * k - 1.0) / a0,
								 (1.0 - k / q + k * k) / a0};
					}
					{
						double k = std::tan(pi * 38.1355 / rate), q = 0.50033;
						double a0 = 1.0 + k / q + k * k;
						highPass = {1.0 / a0, -2.0 / a0, 1.0 / a0, 2.0 * (k * k - 1.0) / a0,
									(1.0 - k / q + k * k) / a0};
					}
				}

				double operator()(double x) { return highPass(shelf(x)); }
			};
		} // namespace

		SoundEnvelope::SoundEnvelope(const int16_t* samples, std::size_t frames, int channels,
									 int rate)
			: duration((float)frames / (float)rate) {
			if (!samples)
				return;

			// Weighted RMS level per window, then the maximum over what follows each
			// window.
			std::vector<Weighting> weighting((std::size_t)channels, Weighting((double)rate));
			std::size_t window = (std::size_t)std::max(rate / kEnvelopeRate, 1);
			for (std::size_t i = 0; i < frames; i += window) {
				std::size_t n = std::min(window, frames - i);
				double sum = 0.0;
				for (std::size_t j = 0; j < n; j++) {
					for (int c = 0; c < channels; c++) {
						double s = weighting[c](samples[(i + j) * channels + c] / 32768.0);
						sum += s * s;
					}
				}
				levels.push_back((float)std::sqrt(sum / (double)(n * channels)));
			}
			for (std::size_t i = levels.size(); i-- > 1;)
				levels[i - 1] = std::max(levels[i - 1], levels[i]);
		}

		float SoundEnvelope::GetLevelAfter(float t) const {
			if (levels.empty())
				return kUnknownLevel;
			std::size_t i = (std::size_t)(std::max(t, 0.0F) * (float)kEnvelopeRate);
			return i < levels.size() ? levels[i] : 0.0F;
		}

		VoiceManager::VoiceManager(IVoiceOutput& output, int sources)
			: output(output), raysLeft(kRayBudget) {
			for (int i = sources; i-- > 0;)
				freeSources.push_back(i);
			// The sources kept out of the budget carry the fade of a stolen voice
			// while its replacement already plays.
			budget = (std::size_t)(sources - std::min(std::max(sources / 8, 1), 8));
		}

		// The level at which the loudest remaining part of the voice is heard; a
		// local voice is heard at its own volume.
		float VoiceManager::Level(const Voice& v, Clock::time_point now) const {
			float gain = v.param.volume;
			if (v.kind == VoiceKind::World) {
				float ref = v.param.referenceDistance;
				float dist = std::max({(v.origin - listener).GetLength(), ref, 1.0e-3F});
				// The output clamps the attenuated gain to 1.
				gain = std::min(gain * ref / dist, 1.0F);
			}
			return gain * v.envelope->GetLevelAfter(Seconds(now - v.start) * v.param.pitch);
		}

		float VoiceManager::Score(const Voice& v, Clock::time_point now) const {
			if (v.kind != VoiceKind::World)
				return kLocalScore;
			return Level(v, now) * (1.0F - (1.0F - kObstructedScore) * v.obstruction);
		}

		// Takes the source of `v`, if it has one. It is back in the pool before the
		// output is told, so that an error there does not lose it.
		void VoiceManager::Detach(Voice& v) {
			if (v.source < 0)
				return;
			int source = v.source;
			v.source = -1;
			freeSources.push_back(source);
			output.StopSource(source);
		}

		// Ends `v` at once.
		void VoiceManager::Release(Voice& v) {
			v.dead = true;
			Detach(v);
		}

		// Makes `v` virtual at once: it may start again, partway through, when it
		// is among the most audible.
		void VoiceManager::Park(Voice& v) {
			v.fadingOut = false;
			v.fadingIn = false;
			v.parking = false;
			Detach(v);
		}

		void VoiceManager::FadeOut(Voice& v, Clock::time_point now) {
			v.fadingOut = true;
			v.fadingIn = false;
			v.parking = false;
			v.fadeStart = now;
			v.fadeFrom = v.gainScale;
		}

		void VoiceManager::SetGainScale(Voice& v, float scale) {
			v.gainScale = scale;
			output.SetSourceGain(v.source, v.param.volume * scale);
		}

		// Removes the voices that ended, and the virtual ones too short to start.
		void VoiceManager::Reap(Clock::time_point now) {
			for (Voice& v : voices) {
				if (v.dead)
					continue;
				float left = v.duration - Seconds(now - v.start);
				if (v.source >= 0 ? left <= -kEndMarginSeconds : left < kMinResumeSeconds)
					Release(v);
			}
			voices.erase(std::remove_if(voices.begin(), voices.end(),
										[](const Voice& v) { return v.dead; }),
						 voices.end());
		}

		// Folds world voice `v` into the same sound started by the same event
		// nearby, if any: uncorrelated levels add as powers, and the one voice is
		// heard from between the two, nearer the louder.
		bool VoiceManager::Merge(const Voice& v, Clock::time_point now) {
			if (v.kind != VoiceKind::World)
				return false;
			for (auto it = voices.rbegin(); it != voices.rend(); ++it) {
				Voice& o = *it;
				if (Seconds(now - o.start) > kEventSeconds)
					break;
				if (o.dead || o.fadingOut || o.kind != VoiceKind::World ||
					!(o.chunk == v.chunk) || o.tag != v.tag ||
					o.param.referenceDistance != v.param.referenceDistance ||
					o.param.pitch != v.param.pitch ||
					(o.origin - v.origin).GetLength() > kMergeDistance)
					continue;
				float power = o.param.volume * o.param.volume;
				float added = v.param.volume * v.param.volume;
				if (power + added > 0.0F) {
					Vector3 shift = (v.origin - o.origin) * (added / (power + added));
					o.origin += shift;
					o.emitterOffset += shift;
				}
				o.param.volume = std::sqrt(power + added);
				if (o.source >= 0) {
					output.SetSourceOrigin(o.source, o.origin);
					SetGainScale(o, o.gainScale);
				}
				return true;
			}
			return false;
		}

		// Keeps the voices within `kMaxVoices` once `v` is added: the quietest
		// waiting one gives way to a louder `v`. Returns false when `v` must not be
		// added.
		bool VoiceManager::MakeRoom(const Voice& v) {
			if (voices.size() < kMaxVoices)
				return true;
			stats.dropped++;
			Voice* quietest = nullptr;
			for (Voice& o : voices) {
				if (!o.dead && o.source < 0 && (!quietest || o.score < quietest->score))
					quietest = &o;
			}
			if (!quietest || v.score <= quietest->score)
				return false;
			Release(*quietest);
			return true;
		}

		// Keeps the emitter of `v` within its limit once `v` is added: its quietest
		// voice stops, one older than the event of `v` before one of that event.
		// Returns false when `v` is the one that must not play.
		bool VoiceManager::CapEmitter(const Voice& v, Clock::time_point now) {
			if (v.emitter == 0)
				return true;
			bool local = v.kind != VoiceKind::World;

			struct Candidate {
				Voice* voice = nullptr;
				bool old = false;
				float level = 0.0F;
				// Whether this one stops before `o`.
				bool Before(const Candidate& o) const {
					return !o.voice || (old != o.old ? old : level < o.level);
				}
			} victim;
			std::size_t count = 0;
			for (Voice& o : voices) {
				if (o.dead || o.fadingOut || o.emitter != v.emitter ||
					(o.kind != VoiceKind::World) != local)
					continue;
				count++;
				Candidate c{&o, Seconds(now - o.start) > kEventSeconds, Level(o, now)};
				if (c.Before(victim))
					victim = c;
			}
			if (count < (local ? kMaxLocalEmitterVoices : kMaxEmitterVoices))
				return true;

			stats.capped++;
			if (victim.old && Level(v, now) <= victim.level)
				return false;
			if (victim.voice->source >= 0)
				FadeOut(*victim.voice, now);
			else
				Release(*victim.voice);
			return true;
		}

		// The obstruction of world voice `v` as it starts: a recent result for the
		// same spot, else every corner while the budget lasts, else its centre alone,
		// which the refresh then completes before any other voice. A start is never
		// left untested: it is the attack of a sound that tells where it comes from.
		void VoiceManager::InitObstruction(Voice& v, Clock::time_point now) {
			if (output.CanObstruct()) {
				// `v` itself is among them when it resumes.
				for (const Voice& o : voices) {
					if (o.rayTested && Seconds(now - o.rayTime) < kRayPeriod &&
						(o.origin - v.origin).GetLength() < kRayReuseDistance &&
						(o.rayEye - listener).GetLength() < kRayReuseDistance) {
						v.blocked = o.blocked;
						v.rayTime = o.rayTime;
						v.rayEye = o.rayEye;
						v.rayTested = true;
						return;
					}
				}
			}
			v.blocked = 0;
			v.rayTested = false;
			if (!output.CanObstruct())
				return;
			if (raysLeft >= kCorners + kRefreshReserve) {
				CastRays(v, kAllCorners, now);
			} else {
				// On top of the budget, at one ray per start.
				if (output.IsBlocked(listener, v.origin))
					v.blocked = kAllCorners;
				stats.rays++;
			}
		}

		// Casts rays from the listener to the `corners` of the cube around `v`.
		void VoiceManager::CastRays(Voice& v, std::uint8_t corners, Clock::time_point now) {
			for (int i = 0; i < kCorners; i++) {
				std::uint8_t bit = (std::uint8_t)(1 << i);
				if (!(corners & bit))
					continue;
				Vector3 corner =
				  v.origin + MakeVector3(i & 1 ? kCornerOffset : -kCornerOffset,
										 i & 2 ? kCornerOffset : -kCornerOffset,
										 i & 4 ? kCornerOffset : -kCornerOffset);
				if (output.IsBlocked(listener, corner))
					v.blocked |= bit;
				else
					v.blocked &= (std::uint8_t)~bit;
				raysLeft--;
				stats.rays++;
			}
			if (corners == kAllCorners)
				v.rayTested = true;
			v.rayTime = now;
			v.rayEye = listener;
		}

		// Spends what the starts left of the budget on the playing world voices,
		// half the corners each: the ones waiting longest first, then the loudest.
		void VoiceManager::RefreshObstruction(Clock::time_point now) {
			if (!output.CanObstruct())
				return;
			struct Due {
				int wait;
				float score;
				Voice* voice;
			};
			std::vector<Due> due;
			for (Voice& v : voices) {
				if (v.source < 0 || v.fadingOut || v.kind != VoiceKind::World)
					continue;
				// A voice that started without rays comes before any other.
				int wait = INT_MAX;
				if (v.rayTested) {
					wait = (int)std::min(Seconds(now - v.rayTime) / kRayPeriod, 1.0e6F);
					if (wait < 1)
						continue;
				}
				due.push_back({wait, Score(v, now), &v});
			}
			std::sort(due.begin(), due.end(), [](const Due& a, const Due& b) {
				return a.wait != b.wait ? a.wait > b.wait : a.score > b.score;
			});
			for (const Due& d : due) {
				if (raysLeft < kCorners / 2)
					break;
				Voice& v = *d.voice;
				if (!v.rayTested) {
					// The voices after it may still afford their half.
					if (raysLeft < kCorners)
						continue;
					CastRays(v, kAllCorners, now);
				} else {
					CastRays(v, kCornerHalves[v.rayPhase], now);
					v.rayPhase = !v.rayPhase;
				}
				float obstruction = Obstruction(v.blocked);
				if (obstruction != v.obstruction) {
					v.obstruction = obstruction;
					output.SetSourceObstruction(v.source, obstruction);
				}
			}
		}

		void VoiceManager::ResetObstruction() {
			for (Voice& v : voices) {
				v.blocked = 0;
				v.rayTested = false;
				if (v.source >= 0 && v.obstruction > 0.0F)
					output.SetSourceObstruction(v.source, 0.0F);
				v.obstruction = 0.0F;
			}
		}

		// `v` must be one of `voices`, so that it owns the source whatever the
		// output raises.
		void VoiceManager::Start(Voice& v, Clock::time_point now) {
			v.source = freeSources.back();
			freeSources.pop_back();

			float elapsed = Seconds(now - v.start);
			bool late = elapsed > kLateSeconds;
			v.fadingIn = late;
			v.fadeStart = now;
			v.gainScale = late ? 0.0F : 1.0F;

			v.obstruction = 0.0F;
			if (v.kind == VoiceKind::World) {
				InitObstruction(v, now);
				v.obstruction = Obstruction(v.blocked);
			}
			output.StartSource(v.source, v, late ? elapsed * v.param.pitch : 0.0F,
							   v.param.volume * v.gainScale, v.obstruction);
		}

		// Gives `v` a source if it deserves one. `v.score` must be up to date.
		bool VoiceManager::TryStart(Voice& v, Clock::time_point now) {
			// The playing voices: how many, the weakest world one, the oldest one,
			// and the one furthest into its fade-out.
			std::size_t live = 0;
			Voice* weakest = nullptr;
			Voice* oldest = nullptr;
			Voice* fading = nullptr;
			for (Voice& o : voices) {
				if (o.source < 0)
					continue;
				if (o.fadingOut) {
					if (!fading || o.fadeStart < fading->fadeStart)
						fading = &o;
					continue;
				}
				live++;
				if (!oldest)
					oldest = &o;
				if (o.kind != VoiceKind::World)
					continue;
				o.score = Score(o, now);
				if (!weakest || o.score < weakest->score)
					weakest = &o;
			}
			bool local = v.kind != VoiceKind::World;

			// The voice that gives its source at once, when none is free: the one
			// furthest into its fade, so that the spare sources do not limit how fast
			// voices are replaced. Without one, a world voice waits; a local one never
			// does, and takes the weakest world voice, else the oldest.
			Voice* cut = nullptr;
			if (freeSources.empty()) {
				cut = fading ? fading : !local ? nullptr : weakest ? weakest : oldest;
				if (!cut)
					return false;
			}

			// Past the budget, the weakest world voice fades out for a local voice, or
			// for a world one that is clearly louder.
			if (live >= budget && cut != weakest) {
				bool steals = weakest && (local || v.score >= weakest->score * kStealMargin);
				if (steals) {
					FadeOut(*weakest, now);
					weakest->parking = true;
					stats.stolen++;
				} else if (!local) {
					return false;
				}
			}

			if (cut) {
				// A voice that was being stopped ends; any other waits.
				if (cut->fadingOut && !cut->parking) {
					Release(*cut);
				} else {
					Park(*cut);
					stats.stolen++;
				}
			}

			Start(v, now);
			return true;
		}

		void VoiceManager::Submit(const VoiceRequest& request, Clock::time_point now) {
			if (!request.chunk || !request.envelope)
				return;

			Reap(now);

			Voice v;
			static_cast<VoiceRequest&>(v) = request;
			v.start = now;
			v.duration = v.envelope->GetDuration() / std::max(v.param.pitch, 0.01F);
			v.score = Score(v, now);
			auto emitter = emitters.find(v.emitter);
			if (v.kind == VoiceKind::World && emitter != emitters.end()) {
				v.emitterOffset = v.origin - emitter->second;
				v.attached = v.emitterOffset.GetLength() <= kAttachDistance;
			}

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
			if (!MakeRoom(v) || !CapEmitter(v, now))
				return;
			voices.push_back(std::move(v));
			if (!TryStart(voices.back(), now))
				stats.deferred++;
		}

		void VoiceManager::StopTagged(int tag, Clock::time_point now) {
			for (Voice& v : voices) {
				if (v.dead || v.tag != tag)
					continue;
				// Already fading out: it must not come back.
				v.parking = false;
				if (v.fadingOut)
					continue;
				if (v.source >= 0)
					FadeOut(v, now);
				else
					Release(v);
			}
		}

		void VoiceManager::MoveEmitter(int emitter, const Vector3& position) {
			if (emitter == 0)
				return;
			auto it = emitters.find(emitter);
			if (it != emitters.end() && it->second == position)
				return;
			emitters[emitter] = position;
			for (Voice& v : voices) {
				if (v.dead || !v.attached || v.emitter != emitter)
					continue;
				v.origin = position + v.emitterOffset;
				if (v.source >= 0)
					output.SetSourceOrigin(v.source, v.origin);
			}
		}

		void VoiceManager::LeaveWorld() {
			emitters.clear();
			for (Voice& v : voices) {
				if (v.fadingOut || v.source < 0)
					Release(v);
			}
		}

		void VoiceManager::UpdateFades(Clock::time_point now) {
			for (Voice& v : voices) {
				if (v.source < 0)
					continue;
				if (v.fadingOut) {
					float t = Seconds(now - v.fadeStart) / kStopFadeSeconds;
					if (t < 1.0F)
						SetGainScale(v, v.fadeFrom * (1.0F - t));
					else if (v.parking)
						Park(v);
					else
						Release(v);
				} else if (v.fadingIn) {
					float t = Seconds(now - v.fadeStart) / kStartFadeSeconds;
					v.fadingIn = t < 1.0F;
					SetGainScale(v, std::min(t, 1.0F));
				}
			}
		}

		// Starts the virtual voices that now deserve a source, and drops the ones
		// that became inaudible.
		void VoiceManager::Promote(Clock::time_point now) {
			std::vector<Voice*> waiting;
			for (Voice& v : voices) {
				if (v.dead || v.source >= 0)
					continue;
				v.score = Score(v, now);
				if (v.score < kCullScore)
					Release(v);
				else
					waiting.push_back(&v);
			}
			// Loudest first; once one fails, the quieter ones would too.
			std::sort(waiting.begin(), waiting.end(),
					  [](const Voice* a, const Voice* b) { return a->score > b->score; });
			for (Voice* v : waiting) {
				if (!TryStart(*v, now))
					break;
				stats.promoted++;
			}
		}

		void VoiceManager::Update(const Vector3& listener, Clock::time_point now) {
			this->listener = listener;
			Reap(now);
			UpdateFades(now);
			Promote(now);
			RefreshObstruction(now);
			// The budget of the next frame starts here, for the sounds played until then.
			raysLeft = kRayBudget;
		}

		VoiceManager::Stats VoiceManager::TakeStats() {
			Stats taken = stats;
			stats = Stats();
			for (const Voice& v : voices) {
				if (v.dead)
					continue;
				if (v.source >= 0)
					taken.live++;
				else
					taken.waiting++;
			}
			return taken;
		}
	} // namespace audio
} // namespace spades
