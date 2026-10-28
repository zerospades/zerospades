/*
 Copyright (c) 2026 ZeroSpades developers.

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
 along with ZeroSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

#include "ForwardingRenderer.h"
#include "GameResources.h"
#include "IAudioDevice.h"
#include "IRenderer.h"
#include <Core/AudioStream.h>
#include <Core/Bitmap.h>
#include <Core/Debug.h>
#include <Core/Exception.h>
#include <Core/FileManager.h>
#include <Core/GameAsset.h>
#include <Core/IAudioStream.h>
#include <Core/VoxelModel.h>
#include <Core/VoxelModelLoader.h>

namespace spades {
	namespace client {
		namespace {
			// The one way each kind of game asset is loaded.
			Handle<IImage> LoadImage(IRenderer& renderer, const std::string& path) {
				return renderer.CreateImage(*Bitmap::Load(path));
			}
			Handle<IModel> LoadModel(IRenderer& renderer, const std::string& path) {
				return renderer.CreateModel(*VoxelModelLoader::Load(path.c_str()));
			}
			Handle<IAudioChunk> LoadSound(IAudioDevice& audio, const std::string& path) {
				return audio.CreateSound(path.c_str());
			}

			template <class T, class Load>
			Handle<T> Register(std::map<std::string, Handle<T>>& cache, const std::string& path,
			                   Load load) {
				auto it = cache.find(path);
				if (it != cache.end())
					return it->second;
				Handle<T> object = load(path);
				cache[path] = object;
				return object;
			}

			/** Draws with a base renderer, and loads through a GameResources. */
			class GameRenderer : public ForwardingRenderer {
				Handle<GameResources> resources;

			protected:
				~GameRenderer() {}

			public:
				GameRenderer(Handle<IRenderer> base, Handle<GameResources> resources)
				    : ForwardingRenderer(std::move(base)), resources(std::move(resources)) {}

				Handle<IImage> RegisterImage(const char* filename) override {
					return resources->RegisterImage(filename);
				}
				Handle<IModel> RegisterModel(const char* filename) override {
					return resources->RegisterModel(filename);
				}
				// The game's files are its own: the software's are the base renderer's.
				std::vector<std::string> GetRegisteredFiles() override { return {}; }
			};

			/** Plays with a base audio device, and loads through a GameResources. */
			class GameAudioDevice : public IAudioDevice {
				Handle<IAudioDevice> base;
				Handle<GameResources> resources;

			protected:
				~GameAudioDevice() {}

			public:
				GameAudioDevice(Handle<IAudioDevice> base, Handle<GameResources> resources)
				    : base(std::move(base)), resources(std::move(resources)) {}

				Handle<IAudioChunk> RegisterSound(const char* name) override {
					return resources->RegisterSound(name);
				}
				std::vector<std::string> GetRegisteredFiles() override { return {}; }
				Handle<IAudioChunk> CreateSound(const char* name) override {
					return base->CreateSound(name);
				}

				void SetGameMap(GameMap* map) override { base->SetGameMap(map); }

				void Play(IAudioChunk* chunk, const Vector3& origin,
				          const AudioParam& param) override {
					base->Play(chunk, origin, param);
				}
				void PlayLocal(IAudioChunk* chunk, const Vector3& origin,
				               const AudioParam& param) override {
					base->PlayLocal(chunk, origin, param);
				}
				void PlayLocal(IAudioChunk* chunk, const AudioParam& param) override {
					base->PlayLocal(chunk, param);
				}
				void Respatialize(const Vector3& eye, const Vector3& front,
				                  const Vector3& up) override {
					base->Respatialize(eye, front, up);
				}
			};
		} // namespace

		GameResources::GameResources(Handle<IRenderer> renderer, Handle<IAudioDevice> audio)
		    : renderer(std::move(renderer)), audio(std::move(audio)) {}

		GameResources::~GameResources() {}

		Handle<IImage> GameResources::RegisterImage(const std::string& path) {
			SPADES_MARK_FUNCTION();
			// Not a file, such as "*white": the renderer makes it, once.
			if (renderer->IsBuiltInImage(path.c_str()))
				return renderer->RegisterImage(path.c_str());
			return Register(images, path,
			                [&](const std::string& p) { return LoadImage(*renderer, p); });
		}

		Handle<IModel> GameResources::RegisterModel(const std::string& path) {
			SPADES_MARK_FUNCTION();
			return Register(models, path,
			                [&](const std::string& p) { return LoadModel(*renderer, p); });
		}

		Handle<IAudioChunk> GameResources::RegisterSound(const std::string& path) {
			SPADES_MARK_FUNCTION();
			return Register(sounds, path,
			                [&](const std::string& p) { return LoadSound(*audio, p); });
		}

		Handle<IRenderer> GameResources::CreateRenderer() {
			return Handle<GameRenderer>::New(renderer, Handle<GameResources>(*this))
			  .Cast<IRenderer>();
		}

		Handle<IAudioDevice> GameResources::CreateAudioDevice() {
			return Handle<GameAudioDevice>::New(audio, Handle<GameResources>(*this))
			  .Cast<IAudioDevice>();
		}

		void GameResources::CheckFile(const std::string& path) {
			SPADES_MARK_FUNCTION();

			switch (GetGameAssetKind(path)) {
				case GameAssetKind::Image: Bitmap::Load(path); break;
				case GameAssetKind::Model: VoxelModelLoader::Load(path.c_str()); break;
				case GameAssetKind::ModelMetadata: {
					std::string model = GetModelPathOfMetadata(path);
					if (FileManager::FileExists(model.c_str()))
						VoxelModelLoader::Load(model.c_str());
					break;
				}
				case GameAssetKind::Sound: {
					// The header is enough to tell a sound from garbage.
					std::unique_ptr<IAudioStream> stream(OpenAudioStream(path));
					break;
				}
				default: break;
			}
		}
	} // namespace client
} // namespace spades
