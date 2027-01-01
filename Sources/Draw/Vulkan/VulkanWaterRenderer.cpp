#include "VulkanWaterRenderer.h"
#include "VulkanSettings.h"
#include "VulkanSceneLights.h"
#include "VulkanRenderer.h"
#include "VulkanFramebufferManager.h"
#include "VulkanBuffer.h"
#include "VulkanImage.h"
#include "VulkanGraphicsPipeline.h"
#include "VulkanPushConstants.h"
#include "VulkanShaderModule.h"
#include "VulkanSpirvCache.h"
#include <Gui/SDLVulkanDevice.h>
#include <Core/Debug.h>
#include <Core/Settings.h>
#include <Core/ConcurrentDispatch.h>
#include <Client/GameMap.h>
#include <kiss_fft130/kiss_fft.h>
#include <cmath>


namespace spades {
	namespace draw {

		// Minimal wave tank interface (ported from GLWaterRenderer)
		class IWaveTank : public ConcurrentDispatch {
		protected:
			float dt;
			int size, samples;

		private:
			uint32_t* bitmap;

			uint32_t MakeBitmapPixel(float dx, float dy, float h) {
				// GL packs as [z,y,x,h] in memory and uploads BGRA→RGBA8 (swap),
				// so the texture ends up R=x, G=y, B=z, A=h. Vulkan uploads bytes
				// verbatim into R8G8B8A8_UNORM, so we need to pre-swap to
				// [x,y,z,h] to land in the same channels.
				const float scale = 200.0F;
				return PackColor(ToFixedSigned8(dx * scale), ToFixedSigned8(dy * scale), 255,
				                 ToFixedSigned8(h * -10.0F));
			}

			void MakeBitmapRow(float* h1, float* h2, float* h3, uint32_t* out) {
				out[0] = MakeBitmapPixel(h2[1] - h2[size - 1], h3[0] - h1[0], h2[0]);
				out[size - 1] = MakeBitmapPixel(h2[0] - h2[size - 2], h3[size - 1] - h1[size - 1], h2[size - 1]);
				for (int x = 1; x < size - 1; x++)
					out[x] = MakeBitmapPixel(h2[x + 1] - h2[x - 1], h3[x] - h1[x], h2[x]);
			}

		public:
			IWaveTank(int size) : size(size) {
				bitmap = new uint32_t[size * size];
				samples = size * size;
			}
			virtual ~IWaveTank() { delete[] bitmap; }
			void SetTimeStep(float dt) { this->dt = dt; }

			int GetSize() const { return size; }

			uint32_t* GetBitmap() const { return bitmap; }

			void MakeBitmap(float* height) {
				MakeBitmapRow(height + (size - 1) * size, height, height + size, bitmap);
				MakeBitmapRow(height + (size - 2) * size, height + (size - 1) * size, height,
							bitmap + (size - 1) * size);
				for (int y = 1; y < size - 1; y++) {
					MakeBitmapRow(height + (y - 1) * size, height + y * size,
									height + (y + 1) * size, bitmap + y * size);
				}
			}
		};

		// SinCos lookup table for FFT wave tank
		struct SinCosTable {
			float sinCoarse[256];
			float cosCoarse[256];
			float sinFine[256];
			float cosFine[256];

		public:
			SinCosTable() {
				for (int i = 0; i < 256; i++) {
					float ang = (float)i / 256.0F * kTwoPi;
					sinCoarse[i] = sinf(ang);
					cosCoarse[i] = cosf(ang);

					ang = (float)i / 65536.0F * kTwoPi;
					sinFine[i] = sinf(ang);
					cosFine[i] = cosf(ang);
				}
			}

			void Compute(unsigned int step, float& outSin, float& outCos) {
				step &= 0xFFFF;
				if (step == 0) {
					outSin = 0;
					outCos = 1.0F;
					return;
				}

				int fine = step & 0xFF;
				int coarse = step >> 8;

				outSin = sinCoarse[coarse];
				outCos = cosCoarse[coarse];

				if (fine != 0) {
					float c = cosFine[fine];
					float s = sinFine[fine];
					float c2 = outCos * c - outSin * s;
					float s2 = outCos * s + outSin * c;
					outCos = c2;
					outSin = s2;
				}
			}
		};

		static SinCosTable sinCosTable;

		// FFT-based wave solver for more realistic waves
		template <int SizeBits> class FFTWaveTank : public IWaveTank {
			enum { Size = 1 << SizeBits, SizeHalf = Size / 2 };
			kiss_fft_cfg fft;

			typedef kiss_fft_cpx Complex;

			struct Cell {
				float magnitude;
				uint32_t phase;
				float phasePerSecond;

				float m00, m01;
				float m10, m11;
			};

			Cell cells[SizeHalf + 1][Size];

			Complex spectrum[SizeHalf + 1][Size];

			Complex temp1[Size];
			Complex temp2[Size];
			Complex temp3[Size][Size];

			float height[Size][Size];

		public:
			FFTWaveTank() : IWaveTank(Size) {
				auto* getRandom = SampleRandomFloat;

				fft = kiss_fft_alloc(Size, 1, NULL, NULL);

				for (int x = 0; x < Size; x++) {
					for (int y = 0; y <= SizeHalf; y++) {
						Cell& cell = cells[y][x];
						if (x == 0 && y == 0) {
							cell.magnitude = 0;
							cell.phasePerSecond = 0.0F;
							cell.phase = 0;
						} else {
							int cx = std::min(x, Size - x);
							float dist = (float)sqrt(cx * cx + y * y);
							float mag = 0.8F / dist / (float)Size;
							mag /= dist;

							float scal = dist / (float)SizeHalf;
							scal *= scal;
							mag *= expf(-scal * 3.0F);

							cell.magnitude = mag;
							cell.phase = static_cast<uint32_t>(SampleRandom());
							cell.phasePerSecond = dist * 1.0E+9F * 128 / Size;
						}

						cell.m00 = getRandom() - getRandom();
						cell.m01 = getRandom() - getRandom();
						cell.m10 = getRandom() - getRandom();
						cell.m11 = getRandom() - getRandom();
					}
				}
			}
			~FFTWaveTank() { kiss_fft_free(fft); }

			void Run() override {
				// advance cells
				for (int x = 0; x < Size; x++) {
					for (int y = 0; y <= SizeHalf; y++) {
						Cell& cell = cells[y][x];
						uint32_t dphase;
						dphase = (uint32_t)(cell.phasePerSecond * dt);
						cell.phase += dphase;

						unsigned int phase = cell.phase >> 16;
						float c, s;
						sinCosTable.Compute(phase, s, c);

						float u, v;
						u = c * cell.m00 + s * cell.m01;
						v = c * cell.m10 + s * cell.m11;

						spectrum[y][x].r = u * cell.magnitude;
						spectrum[y][x].i = v * cell.magnitude;
					}
				}

				// rfft
				for (int y = 0; y <= SizeHalf; y++) {
					for (int x = 0; x < Size; x++)
						temp1[x] = spectrum[y][x];

					kiss_fft(fft, temp1, temp2);

					if (y == 0) {
						for (int x = 0; x < Size; x++)
							temp3[x][0] = temp2[x];
					} else if (y == SizeHalf) {
						for (int x = 0; x < Size; x++) {
							temp3[x][SizeHalf].r = temp2[x].r;
							temp3[x][SizeHalf].i = 0.0F;
						}
					} else {
						for (int x = 0; x < Size; x++) {
							temp3[x][y] = temp2[x];
							temp3[x][Size - y].r = temp2[x].r;
							temp3[x][Size - y].i = -temp2[x].i;
						}
					}
				}
				for (int x = 0; x < Size; x++) {
					kiss_fft(fft, temp3[x], temp2);
					for (int y = 0; y < Size; y++)
						height[x][y] = temp2[y].r;
				}

				MakeBitmap((float*)height);
			}
		};

		// FTCS PDE solver (fallback)
		class StandardWaveTank : public IWaveTank {
			float* height;
			float* heightFiltered;
			float* velocity;

			template <bool xy> void DoPDELine(float* vy, float* y1, float* y2, float* yy) {
				int pitch = xy ? size : 1;
				for (int i = 0; i < size; i++) {
					float v1 = *y1, v2 = *y2, v = *yy;
					float force = v1 + v2 - (v + v);
					force *= dt * 80.0F;
					*vy += force;

					y1 += pitch;
					y2 += pitch;
					yy += pitch;
					vy += pitch;
				}
			}

			template <bool xy> void Denoise(float* arr) {
				int pitch = xy ? size : 1;
				if ((arr[0] > 0.0F && arr[(size - 1) * pitch] < 0.0F && arr[pitch] < 0.0F) ||
				    (arr[0] < 0.0F && arr[(size - 1) * pitch] > 0.0F && arr[pitch] > 0.0F)) {
					float ttl = (arr[1] + arr[(size - 1) * pitch]) * 0.5F;
					arr[0] = ttl;
				}
				if ((arr[(size - 1) * pitch] > 0.0F && arr[(size - 2) * pitch] < 0.0F &&
				     arr[0] < 0.0F) ||
				    (arr[(size - 1) * pitch] < 0.0F && arr[(size - 2) * pitch] > 0.0F &&
				     arr[0] > 0.0F)) {
					float ttl = (arr[0] + arr[(size - 2) * pitch]) * 0.5F;
					arr[(size - 1) * pitch] = ttl;
				}
				for (int i = 1; i < size - 1; i++) {
					if ((arr[i * pitch] > 0.0F && arr[(i - 1) * pitch] < 0.0F &&
					     arr[(i + 1) * pitch] < 0.0F) ||
					    (arr[i * pitch] < 0.0F && arr[(i - 1) * pitch] > 0.0F &&
					     arr[(i + 1) * pitch] > 0.0F)) {
						float ttl = (arr[(i + 1) * pitch] + arr[(i - 1) * pitch]) * 0.5F;
						arr[i * pitch] = ttl;
					}
				}
			}

		public:
			StandardWaveTank(int size) : IWaveTank(size) {
				height = new float[size * size];
				heightFiltered = new float[size * size];
				velocity = new float[size * size];
				std::fill(height, height + size * size, 0.0F);
				std::fill(velocity, velocity + size * size, 0.0F);
			}

			~StandardWaveTank() {
				delete[] height;
				delete[] heightFiltered;
				delete[] velocity;
			}

			void Run() override {
				// advance time
				for (int i = 0; i < samples; i++)
					height[i] += velocity[i] * dt;

				// solve ddz/dtt = c^2 (ddz/dxx + ddz/dyy)

				// do ddz/dyy
				DoPDELine<false>(velocity, height + (size - 1) * size, height + size, height);
				DoPDELine<false>(velocity + (size - 1) * size, height + (size - 2) * size, height,
					height + (size - 1) * size);
				for (int y = 1; y < size - 1; y++) {
					DoPDELine<false>(velocity + y * size, height + (y - 1) * size,
									height + (y + 1) * size, height + y * size);
				}

				// do ddz/dxx
				DoPDELine<true>(velocity, height + (size - 1), height + 1, height);
				DoPDELine<true>(velocity + (size - 1), height + (size - 2), height, height + (size - 1));
				for (int x = 1; x < size - 1; x++)
					DoPDELine<true>(velocity + x, height + (x - 1), height + (x + 1), height + x);

				// make average 0
				float sum = 0.0F;
				for (int i = 0; i < samples; i++)
					sum += height[i];
				sum /= (float)samples;
				for (int i = 0; i < samples; i++)
					height[i] -= sum;

				// limit energy
				sum = 0.0F;
				for (int i = 0; i < samples; i++) {
					sum += height[i] * height[i];
					sum += velocity[i] * velocity[i];
				}
				sum = sqrtf(sum / (float)samples / 2.0F) * 80.0F;
				if (sum > 1.0F) {
					sum = 1.0F / sum;
					for (int i = 0; i < samples; i++) {
						height[i] *= sum;
						velocity[i] *= sum;
					}
				}

				// denoise
				for (int i = 0; i < size; i++)
					Denoise<true>(height + i);
				for (int i = 0; i < size; i++)
					Denoise<false>(height + i * size);

				// add randomness
				int count = (int)floorf(dt * 600.0F);
				if (count > 400)
					count = 400;

				for (int i = 0; i < count; i++) {
					int ox = SampleRandomInt(0, size - 3);
					int oy = SampleRandomInt(0, size - 3);
					static const float gauss[] = {
						0.225610111284052F, 0.548779777431897F, 0.225610111284052F
					};
					float strength = (SampleRandomFloat() - SampleRandomFloat()) * 0.15F * 100.0F;
					for (int x = 0; x < 3; x++)
					for (int y = 0; y < 3; y++) {
						velocity[(x + ox) + (y + oy) * size] += strength * gauss[x] * gauss[y];
					}
				}

				for (int i = 0; i < samples; i++)
					heightFiltered[i] = height[i]; // * height[i] * 100.0F;

				// build bitmap
				MakeBitmap(heightFiltered);
			}
		};

		// A colour of the map, linearized as GL does. GL packs [B,G,R,A] in memory
		// and uploads BGRA→RGBA8 (driver swaps). Vulkan textureImage is
		// R8G8B8A8_UNORM with no swizzle on copy, so the bytes are packed as
		// [R,G,B,A] directly.
		static uint32_t LinearizeColor(uint32_t v) {
			const IntVector3 col = IntVectorFromColor(v);
			const auto square = [](int c) { return (c * c + 128) >> 8; };
			return PackColor(square(col.x), square(col.y), square(col.z));
		}

		VulkanWaterRenderer::VulkanWaterRenderer(VulkanRenderer& r, client::GameMap* map)
	: renderer(r), device(r.GetDevice()), waterQuality(r.GetSettings().r_water),
	  gameMap(map), descriptorSetLayout(VK_NULL_HANDLE), pipelineLayout(VK_NULL_HANDLE),
	  waterPipeline(VK_NULL_HANDLE), descriptorPool(VK_NULL_HANDLE), waveStagingBufferSize(0) {
			SPADES_MARK_FUNCTION();
			SPLog("VulkanWaterRenderer created");

			{
				const uint32_t slots = device->GetMaxFramesInFlight();
				VkQueryPoolCreateInfo queryInfo{};
				queryInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
				queryInfo.queryType = VK_QUERY_TYPE_OCCLUSION;
				queryInfo.queryCount = slots;
				if (vkCreateQueryPool(device->GetDevice(), &queryInfo, nullptr,
				                      &occlusionQueryPool) != VK_SUCCESS)
					SPRaise("Failed to create the water's occlusion query pool");
				occlusionQueryIssuedLastUse.assign(slots, false);
				occlusionQueryIssued.assign(slots, false);
			}

			if (!map)
				return;

			CreateMapResources();

			// Build mesh
			{
				std::vector<float> vertices;
				std::vector<uint32_t> indices;

				int meshSize = 16;
				if (waterQuality >= 2)
					meshSize = 128;
				float meshSizeInv = 1.0F / (float)meshSize;
				for (int y = -meshSize; y <= meshSize; y++) {
					for (int x = -meshSize; x <= meshSize; x++) {
						float vx = (float)(x)*meshSizeInv;
						float vy = (float)(y)*meshSizeInv;
						vx *= vx * vx;
						vy *= vy * vy;
						vertices.push_back(vx);
						vertices.push_back(vy);
					}
				}
#define VID(x, y) (((x) + meshSize) + ((y) + meshSize) * (meshSize * 2 + 1))
				for (int x = -meshSize; x < meshSize; x++) {
					for (int y = -meshSize; y < meshSize; y++) {
						indices.push_back(VID(x, y));
						indices.push_back(VID(x + 1, y));
						indices.push_back(VID(x, y + 1));

						indices.push_back(VID(x + 1, y));
						indices.push_back(VID(x + 1, y + 1));
						indices.push_back(VID(x, y + 1));
					}
				}

				if (!vertices.empty()) {
					size_t vbSize = vertices.size() * sizeof(float);
					vertexBuffer = Handle<VulkanBuffer>::New(device, vbSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
						VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
					void* vdata = vertexBuffer->Map();
					memcpy(vdata, vertices.data(), vbSize);
					vertexBuffer->Unmap();
				}

				if (!indices.empty()) {
					size_t ibSize = indices.size() * sizeof(uint32_t);
					indexBuffer = Handle<VulkanBuffer>::New(device, ibSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
						VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
					void* idata = indexBuffer->Map();
					memcpy(idata, indices.data(), ibSize);
					indexBuffer->Unmap();

					numIndices = static_cast<unsigned int>(indices.size());
				}
			}
		}

		VulkanWaterRenderer::~VulkanWaterRenderer() {
			SPADES_MARK_FUNCTION();
			SPLog("VulkanWaterRenderer destroyed");

			if (occlusionQueryPool != VK_NULL_HANDLE)
				vkDestroyQueryPool(device->GetDevice(), occlusionQueryPool, nullptr);

			// free wave tanks
			for (void* p : waveTanksPlaceholder) {
				IWaveTank* t = (IWaveTank*)p;
				t->Join();
				delete t;
			}
			waveTanksPlaceholder.clear();

			// Destroy images and buffers
			// VulkanImage and VulkanBuffer are ref-counted (Handle) and will be freed automatically

			CleanupDescriptorResources();
		}

		void VulkanWaterRenderer::CreateMapResources() {
			SPADES_MARK_FUNCTION();
			SPAssert(gameMap);

			// The water's colour, from the map, refreshed in full on the next upload
			w = gameMap->Width();
			h = gameMap->Height();
			updateBitmapPitch = (w + 31) / 32;
			updateBitmap.assign(updateBitmapPitch * h, 0xffffffffUL);
			bitmap.assign(w * h, 0xffffffffUL);

			textureImage = Handle<VulkanImage>::New(device, w, h, VK_FORMAT_R8G8B8A8_UNORM,
				VK_IMAGE_TILING_OPTIMAL,
				VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
				VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
			// VulkanImage's constructor only creates the view; sampler stays VK_NULL_HANDLE
			// until we call CreateSampler. Skipping this binds a null sampler in the water
			// descriptor set, and the shader reads zero from mainTexture/waveTexture.
			textureImage->CreateSampler(VK_FILTER_LINEAR, VK_FILTER_LINEAR,
				VK_SAMPLER_ADDRESS_MODE_REPEAT);

			// Wave tanks (FFT solvers), replacing any there were
			for (void* p : waveTanksPlaceholder) {
				IWaveTank* t = (IWaveTank*)p;
				t->Join();
				delete t;
			}
			waveTanksPlaceholder.clear();
			waveStagingBufferPool.clear();
			waveStagingFresh = false;

			const float maxAniso = renderer.GetSettings().r_maxAnisotropy;
			const size_t numLayers = (waterQuality >= 2) ? 3 : 1;
			for (size_t i = 0; i < numLayers; i++) {
				IWaveTank* tank;
				if (waterQuality >= 3)
					tank = new FFTWaveTank<8>();
				else
					tank = new FFTWaveTank<7>();
				waveTanksPlaceholder.push_back((void*)tank);
			}

			IWaveTank* tank = (IWaveTank*)waveTanksPlaceholder[0];
			uint32_t size = tank->GetSize();
			uint32_t mipLevels = static_cast<uint32_t>(std::floor(std::log2(size))) + 1;

			if (numLayers == 1) {
				// Single layer - use 2D texture with mipmaps
				waveImage = Handle<VulkanImage>::New(device, size, size, 1, mipLevels,
					VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL,
					VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
					VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
				waveImage->CreateSampler(VK_FILTER_LINEAR, VK_FILTER_LINEAR,
					VK_SAMPLER_ADDRESS_MODE_REPEAT, maxAniso);
			} else {
				// Multiple layers - use 2D array texture with mipmaps
				waveImageArray = Handle<VulkanImage>::New(device, size, size,
					static_cast<uint32_t>(numLayers), mipLevels,
					VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL,
					VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
					VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
				waveImageArray->CreateSampler(VK_FILTER_LINEAR, VK_FILTER_LINEAR,
					VK_SAMPLER_ADDRESS_MODE_REPEAT, maxAniso);
			}

			// Staging for the wave uploads: a buffer per layer for each frame in
			// flight, as a frame rewrites its own while the GPU may still be
			// copying from the previous frame's
			waveStagingBufferSize = size * size * sizeof(uint32_t);
			const size_t stagingCount = numLayers * device->GetMaxFramesInFlight();
			for (size_t i = 0; i < stagingCount; i++) {
				waveStagingBufferPool.push_back(Handle<VulkanBuffer>::New(
					device, waveStagingBufferSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
					VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
			}
		}

		// The shaders of a water quality (`r_water`), matching the GL renderer's
		static const char* WaterShaderName(int waterQuality) {
			return waterQuality >= 3 ? "Water3" : waterQuality >= 2 ? "Water2" : "Water";
		}
		static std::string WaterShaderPath(int waterQuality, const char* stage) {
			return std::string("Shaders/Vulkan/") + WaterShaderName(waterQuality) + ".vk." + stage +
			       ".spv";
		}

		void VulkanWaterRenderer::PreloadShaders(VulkanRenderer& r) {
			SPADES_MARK_FUNCTION();
			SPLog("Preloading Vulkan water shaders");
			const int waterLevel = r.GetSettings().r_water;
			const std::string vs = WaterShaderPath(waterLevel, "vs");
			const std::string fs = WaterShaderPath(waterLevel, "fs");
			SpirvCache::Preload({vs.c_str(), fs.c_str()});
		}

		void VulkanWaterRenderer::CreateLayouts() {
			VkDevice vkDevice = device->GetDevice();

			// Set 0, as the shaders declare it (Water*.vk.vs, Water*.vk.fs):
			//   0 screenTexture, 1 depthTexture, 2 mainTexture: the scene behind the
			//     water and the water's colour
			//   3 waveTexture: the one wave layer of `r_water` 1
			//   5 WaterMatricesUBO
			//   6 mirrorTexture, from `r_water` 2, and 7 mirrorDepthTexture, at 3
			//   8 waveTextureArray: the wave layers from `r_water` 2, which the
			//     vertex shader displaces the surface by too
			const VkShaderStageFlags fs = VK_SHADER_STAGE_FRAGMENT_BIT;
			const VkShaderStageFlags vs = VK_SHADER_STAGE_VERTEX_BIT;
			const VkDescriptorType sampler = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			std::vector<VkDescriptorSetLayoutBinding> bindings = {
			  {0, sampler, 1, fs, nullptr},
			  {1, sampler, 1, fs, nullptr},
			  {2, sampler, 1, fs, nullptr},
			  // The fragment shader reads the view matrix for the screen-space
			  // reflections of `r_water` 3
			  {5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, waterQuality >= 3 ? (vs | fs) : vs, nullptr},
			};
			if (waterQuality >= 2) {
				bindings.push_back({6, sampler, 1, fs, nullptr});
				bindings.push_back({8, sampler, 1, vs | fs, nullptr});
			} else {
				bindings.push_back({3, sampler, 1, fs, nullptr});
			}
			if (waterQuality >= 3)
				bindings.push_back({7, sampler, 1, fs, nullptr});

			VkDescriptorSetLayoutCreateInfo setInfo{};
			setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
			setInfo.bindingCount = static_cast<uint32_t>(bindings.size());
			setInfo.pBindings = bindings.data();
			if (vkCreateDescriptorSetLayout(vkDevice, &setInfo, nullptr, &descriptorSetLayout) !=
			    VK_SUCCESS)
				SPRaise("Failed to create water descriptor set layout");

			// Set 1 is the model shadows' in the lit pipelines, which the water
			// lacks; set 2 is the frame's dynamic lights, as in those pipelines
			VulkanSceneLights& lights = renderer.GetSceneLights();
			const VkDescriptorSetLayout setLayouts[] = {descriptorSetLayout,
			                                            lights.GetEmptySetLayout(),
			                                            lights.GetSetLayout()};
			const VkPushConstantRange pushConstants =
			  PushConstantRange<WaterPushConstants>(VK_SHADER_STAGE_FRAGMENT_BIT);

			VkPipelineLayoutCreateInfo layoutInfo{};
			layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
			layoutInfo.setLayoutCount = 3;
			layoutInfo.pSetLayouts = setLayouts;
			layoutInfo.pushConstantRangeCount = 1;
			layoutInfo.pPushConstantRanges = &pushConstants;
			if (vkCreatePipelineLayout(vkDevice, &layoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
				SPRaise("Failed to create water pipeline layout");
		}

		void VulkanWaterRenderer::GameMapChanged(int x, int y, int z, client::GameMap* map) {
			SPADES_MARK_FUNCTION();
			if (map != gameMap)
				return;
			if (z < 63)
				return;
			MarkUpdate(x, y);
		}

	void VulkanWaterRenderer::SetGameMap(client::GameMap* map) {
		SPADES_MARK_FUNCTION();

		// Mark mainTexture dirty whenever we're given a (potentially new) map,
		// but only when the destination map is non-null AND our textures exist.
		// Demo replays decode their block data into the SAME GameMap that was
		// already wired up here, so without re-marking we'd keep the pre-decode
		// dirt-defaults. Conversely, doing this with map==nullptr (shutdown) or
		// before the textures/bitmap have been allocated would leave a dirty
		// updateBitmap that triggers GetColor on a stale pointer next frame.
		if (map && !updateBitmap.empty()) {
			std::fill(updateBitmap.begin(), updateBitmap.end(), 0xffffffffUL);
		}

		if (gameMap == map)
			return;

		gameMap = map;

		// If we now have a valid map and textures don't exist, create them
		if (gameMap && !textureImage) {
			SPLog("SetGameMap: Creating water resources for new map");
			CreateMapResources();

			// The descriptor sets may already have been created (with no images,
			// because the map loaded after the renderer) — point them at the
			// images we just created so mainTexture/waveTexture aren't left unbound.
			RebindStaticTextures();
		}
	}

		void VulkanWaterRenderer::Realize() {
			SPADES_MARK_FUNCTION();
		SPLog("VulkanWaterRenderer::Realize: creating pipeline");

		// Create water resources if not already created (in case constructor returned early due to null map)
		if (!textureImage && gameMap) {
			SPLog("Creating water resources (textures, wave images)");
			CreateMapResources();
		}

		// Build mesh if not already built (in case constructor returned early due to null map)
		if (numIndices == 0) {
			SPLog("Building water mesh");
			std::vector<float> vertices;
			std::vector<uint32_t> indices;

			int meshSize = 16;
			if (waterQuality >= 2)
				meshSize = 128;
			float meshSizeInv = 1.0F / (float)meshSize;
			for (int y = -meshSize; y <= meshSize; y++) {
				for (int x = -meshSize; x <= meshSize; x++) {
					float vx = (float)(x)*meshSizeInv;
					float vy = (float)(y)*meshSizeInv;
					vx *= vx * vx;
					vy *= vy * vy;
					vertices.push_back(vx);
					vertices.push_back(vy);
				}
			}
#define VID(x, y) (((x) + meshSize) + ((y) + meshSize) * (meshSize * 2 + 1))
			for (int x = -meshSize; x < meshSize; x++) {
				for (int y = -meshSize; y < meshSize; y++) {
					indices.push_back(VID(x, y));
					indices.push_back(VID(x + 1, y));
					indices.push_back(VID(x, y + 1));

					indices.push_back(VID(x + 1, y));
					indices.push_back(VID(x + 1, y + 1));
					indices.push_back(VID(x, y + 1));
				}
			}

			if (!vertices.empty()) {
				size_t vbSize = vertices.size() * sizeof(float);
				vertexBuffer = Handle<VulkanBuffer>::New(device, vbSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
					VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
				void* vdata = vertexBuffer->Map();
				memcpy(vdata, vertices.data(), vbSize);
				vertexBuffer->Unmap();
			}

			if (!indices.empty()) {
				size_t ibSize = indices.size() * sizeof(uint32_t);
				indexBuffer = Handle<VulkanBuffer>::New(device, ibSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
					VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
				void* idata = indexBuffer->Map();
				memcpy(idata, indices.data(), ibSize);
				indexBuffer->Unmap();

				numIndices = static_cast<unsigned int>(indices.size());
				SPLog("Water mesh built: %d indices", numIndices);
			}
		}

		CreateLayouts();

		// Create descriptor resources
		CreateDescriptorPool();
		CreateUniformBuffers();
		CreateDescriptorSets();

		VkDevice vkDevice = device->GetDevice();
		VulkanShaderModule vs(vkDevice, WaterShaderPath(waterQuality, "vs"));
		VulkanShaderModule fs(vkDevice, WaterShaderPath(waterQuality, "fs"));

		VulkanGraphicsPipeline desc;
		desc.AddStage(VK_SHADER_STAGE_VERTEX_BIT, vs);
		desc.AddStage(VK_SHADER_STAGE_FRAGMENT_BIT, fs);
		// Two floats per vertex (vec2)
		desc.vertexBindings = {{0, sizeof(float) * 2, VK_VERTEX_INPUT_RATE_VERTEX}};
		desc.vertexAttributes = {{0, 0, VK_FORMAT_R32G32_SFLOAT, 0}};
		// GL disables CullFace before drawing water (GLRenderer.cpp), so the water
		// surface is double-sided here too. Otherwise back-face culling can drop
		// the whole plane depending on view direction / mesh winding.
		desc.rasterization.cullMode = VK_CULL_MODE_NONE;
		desc.rasterization.frontFace = VK_FRONT_FACE_CLOCKWISE; // Account for negative viewport height (Y-flip)
		// Match the scene render pass sample count (MSAA); the water surface
		// draws into the multisampled scene via the water render pass.
		desc.multisample.rasterizationSamples = device->GetSampleCount();
		desc.depthStencil.depthTestEnable = VK_TRUE;
		desc.depthStencil.depthWriteEnable = VK_FALSE; // transparent water
		// GL uses DepthFunc(Less), but with our IsSolid hack mirroring GL's,
		// the z=63 water-surface blocks land at the exact same projected depth
		// as the water plane. LESS would strictly fail for equal depths and
		// the water plane would never tint those blocks, leaving the bare
		// (often dirt-default) z=63 block colors showing through. Use LEQUAL
		// so the water plane always draws on top in that tie.
		desc.depthStencil.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
		desc.colorAttachments = {VulkanGraphicsPipeline::BlendedAttachment(
		  VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
		  VK_BLEND_FACTOR_ZERO)};
		desc.layout = pipelineLayout;
		// The water render pass (with LOAD_OP to preserve scene content)
		desc.renderPass = renderer.GetFramebufferManager()->GetContinueRenderPass();
		waterPipeline = desc.Create(vkDevice, renderer.GetPipelineCache(), "water");

		SPLog("VulkanWaterRenderer pipeline and descriptors created");
		}

	void VulkanWaterRenderer::RenderSunlightPass(VkCommandBuffer commandBuffer) {
		SPADES_MARK_FUNCTION();

		// Lazy initialization: realize pipeline on first use
		if (waterPipeline == VK_NULL_HANDLE) {
			Realize();
		}

		if (waterPipeline == VK_NULL_HANDLE || numIndices == 0) {
			SPLog("Early return: waterPipeline or numIndices is 0");
			return;
		}

		// Get current frame index for proper double/triple buffering
		uint32_t frameIndex = renderer.GetCurrentFrameIndex();

		// Update uniform buffers with current renderer state
		UpdateUniformBuffers(frameIndex);

		// Update descriptor sets with textures and uniform buffers
		VulkanFramebufferManager* fbManager = renderer.GetFramebufferManager();
		Handle<VulkanImage> activeWaveImage = waveImageArray ? waveImageArray : waveImage;
		if (!fbManager || !textureImage || !activeWaveImage) {
			SPLog("Warning: Missing required resources - fbManager=%p, textureImage=%p, activeWaveImage=%p",
			      fbManager, textureImage.GetPointerOrNull(), activeWaveImage.GetPointerOrNull());
			return;
		}

		// Get screen copy images for refraction (copy of main scene, not the render
		// target): the colour's single-sample copy, and the scene's depth as it
		// is sampled, drawn before the water's pass.
		Handle<VulkanImage> screenImage = fbManager->GetWaterRefractionColorImage();
		Handle<VulkanImage> depthImage = fbManager->GetWaterRefractionDepthImage();

		if (!screenImage || !depthImage) {
			SPLog("Warning: Screen copy textures not available");
			return;
		}

		// Only update dynamic descriptors that change per-frame
		// Static descriptors (bindings 2, 3/8, 5) are pre-bound in CreateDescriptorSets()
		std::vector<VkWriteDescriptorSet> descriptorWrites;
		std::vector<VkDescriptorImageInfo> imageInfos; // Keep alive until vkUpdateDescriptorSets
		imageInfos.reserve(4);

		// Binding 0: screenTexture (from framebuffer) - dynamic
		imageInfos.push_back({});
		imageInfos.back().imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		imageInfos.back().imageView = screenImage->GetImageView();
		imageInfos.back().sampler = screenImage->GetSampler();

		VkWriteDescriptorSet screenTextureWrite{};
		screenTextureWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		screenTextureWrite.dstSet = descriptorSets[frameIndex];
		screenTextureWrite.dstBinding = 0;
		screenTextureWrite.dstArrayElement = 0;
		screenTextureWrite.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		screenTextureWrite.descriptorCount = 1;
		screenTextureWrite.pImageInfo = &imageInfos.back();
		descriptorWrites.push_back(screenTextureWrite);

		// Binding 1: depthTexture (from framebuffer) - dynamic
		imageInfos.push_back({});
		imageInfos.back().imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		imageInfos.back().imageView = depthImage->GetImageView();
		imageInfos.back().sampler = depthImage->GetSampler();

		VkWriteDescriptorSet depthTextureWrite{};
		depthTextureWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		depthTextureWrite.dstSet = descriptorSets[frameIndex];
		depthTextureWrite.dstBinding = 1;
		depthTextureWrite.dstArrayElement = 0;
		depthTextureWrite.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		depthTextureWrite.descriptorCount = 1;
		depthTextureWrite.pImageInfo = &imageInfos.back();
		descriptorWrites.push_back(depthTextureWrite);

		// Bindings 2, 3/8, 5 are pre-bound (static) - no update needed

		// Binding 6: mirrorTexture (for reflections) - dynamic, only for r_water >= 2
		// Binding 7: mirrorDepthTexture (for depth-aware reflections) - dynamic, only for r_water >= 3
		if (waterQuality >= 2) {
			Handle<VulkanImage> mirrorColorImage = fbManager->GetWaterMirrorColorImage();
			if (mirrorColorImage) {
				imageInfos.push_back({});
				imageInfos.back().imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
				imageInfos.back().imageView = mirrorColorImage->GetImageView();
				imageInfos.back().sampler = mirrorColorImage->GetSampler();

				VkWriteDescriptorSet mirrorColorWrite{};
				mirrorColorWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				mirrorColorWrite.dstSet = descriptorSets[frameIndex];
				mirrorColorWrite.dstBinding = 6;
				mirrorColorWrite.dstArrayElement = 0;
				mirrorColorWrite.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				mirrorColorWrite.descriptorCount = 1;
				mirrorColorWrite.pImageInfo = &imageInfos.back();
				descriptorWrites.push_back(mirrorColorWrite);
			} else {
				SPLog("WARNING: mirrorColorImage is null, skipping binding 6");
			}

			if (waterQuality >= 3) {
				Handle<VulkanImage> mirrorDepthImage = fbManager->GetWaterMirrorDepthImage();
				if (mirrorDepthImage) {
					imageInfos.push_back({});
					imageInfos.back().imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
					imageInfos.back().imageView = mirrorDepthImage->GetImageView();
					imageInfos.back().sampler = mirrorDepthImage->GetSampler();

					VkWriteDescriptorSet mirrorDepthWrite{};
					mirrorDepthWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
					mirrorDepthWrite.dstSet = descriptorSets[frameIndex];
					mirrorDepthWrite.dstBinding = 7;
					mirrorDepthWrite.dstArrayElement = 0;
					mirrorDepthWrite.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
					mirrorDepthWrite.descriptorCount = 1;
					mirrorDepthWrite.pImageInfo = &imageInfos.back();
					descriptorWrites.push_back(mirrorDepthWrite);
				} else {
					SPLog("WARNING: mirrorDepthImage is null, skipping binding 7");
				}
			}
		} else {
		}

		// Update only dynamic descriptor sets
		vkUpdateDescriptorSets(device->GetDevice(), static_cast<uint32_t>(descriptorWrites.size()),
		                      descriptorWrites.data(), 0, nullptr);

		// Bind pipeline
		vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, waterPipeline);

		// Dynamic viewport/scissor
		// Drawn into the scene, at its size
		VkExtent2D extent{static_cast<uint32_t>(renderer.GetRenderWidth()),
		                  static_cast<uint32_t>(renderer.GetRenderHeight())};
		VkViewport vp{};
		vp.x = 0.0f;
		vp.y = (float)extent.height;
		vp.width = (float)extent.width;
		vp.height = -(float)extent.height;
		vp.minDepth = 0.0f;
		vp.maxDepth = 1.0f;
		vkCmdSetViewport(commandBuffer, 0, 1, &vp);

		VkRect2D scissor{};
		scissor.offset = {0, 0};
		scissor.extent = extent;
		vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

		// Bind descriptor sets: the water's own, and the frame's dynamic lights
		// (set 2), which fall on it in this same draw
		vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
		                       pipelineLayout, 0, 1,
		                       &descriptorSets[frameIndex], 0, nullptr);
		VkDescriptorSet lightSet =
		  renderer.GetSceneLights().GetDescriptorSet(renderer.GetCurrentFrameIndex());
		vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
		                        pipelineLayout, 2, 1, &lightSet, 0, nullptr);

		// Push constants for per-frame water data (replaces WaterUBO)
		vkCmdPushConstants(commandBuffer, pipelineLayout,
		                   VK_SHADER_STAGE_FRAGMENT_BIT, 0,
		                   sizeof(waterPushConstants), &waterPushConstants);

		// Bind vertex/index buffers
		VkDeviceSize offset = 0;
		VkBuffer vbuf = vertexBuffer->GetBuffer();
		vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vbuf, &offset);
		vkCmdBindIndexBuffer(commandBuffer, indexBuffer->GetBuffer(), 0, VK_INDEX_TYPE_UINT32);

		// Draw, counting what passes the depth test when the reflections ask for
		// it (WasRecentlySeen)
		const uint32_t querySlot = renderer.GetCurrentFrameIndex();
		if (countingThisFrame) {
			vkCmdBeginQuery(commandBuffer, occlusionQueryPool, querySlot, 0);
			vkCmdDrawIndexed(commandBuffer, numIndices, 1, 0, 0, 0);
			vkCmdEndQuery(commandBuffer, occlusionQueryPool, querySlot);
			occlusionQueryIssued[querySlot] = true;
		} else {
			vkCmdDrawIndexed(commandBuffer, numIndices, 1, 0, 0, 0);
		}
	}

	void VulkanWaterRenderer::BeginOcclusionQueryFrame(VkCommandBuffer commandBuffer,
	                                                   bool count) {
		const uint32_t slot = renderer.GetCurrentFrameIndex();
		occlusionQueryIssuedLastUse[slot] = occlusionQueryIssued[slot];
		occlusionQueryIssued[slot] = false;
		countingThisFrame = count;
		if (count)
			vkCmdResetQueryPool(commandBuffer, occlusionQueryPool, slot, 1);
	}

	bool VulkanWaterRenderer::ReadOcclusionQuery(uint32_t slot, bool& seen) {
		// The samples that passed, then whether that count is available
		std::uint64_t result[2] = {0, 0};
		const VkResult status = vkGetQueryPoolResults(
		  device->GetDevice(), occlusionQueryPool, slot, 1, sizeof(result), result,
		  sizeof(result), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
		if ((status != VK_SUCCESS && status != VK_NOT_READY) || result[1] == 0)
			return false;
		seen = result[0] != 0;
		return true;
	}

	bool VulkanWaterRenderer::WasRecentlySeen() {
		const uint32_t slots = static_cast<uint32_t>(occlusionQueryIssued.size());
		const uint32_t slot = renderer.GetCurrentFrameIndex();
		const uint32_t lastSlot = (slot + slots - 1) % slots;

		bool seen = true;
		// The last frame's count, as GL reads it, if the GPU has got that far
		if (lastSlot != slot && occlusionQueryIssued[lastSlot] &&
		    ReadOcclusionQuery(lastSlot, seen))
			return seen;
		// Else this frame slot's, from the frame before
		if (occlusionQueryIssuedLastUse[slot] && ReadOcclusionQuery(slot, seen))
			return seen;
		return true;
	}

	void VulkanWaterRenderer::MarkUpdate(int x, int y) {
			x &= w - 1;
			y &= h - 1;
			updateBitmap[(x >> 5) + y * updateBitmapPitch] |= 1UL << (x & 31);
		}

		void VulkanWaterRenderer::UpdateSimulation(float dt) {
			SPADES_MARK_FUNCTION();

			// Wait for simulations from previous frame to complete
			for (size_t i = 0; i < waveTanksPlaceholder.size(); i++) {
				IWaveTank* t = (IWaveTank*)waveTanksPlaceholder[i];
				t->Join();
			}

			// Take what they made into this frame slot's staging while no tank is
			// running, as GL uploads between its join and its start: a tank
			// rewrites its bitmap as soon as it is started again.
			if (!waveTanksPlaceholder.empty()) {
				IWaveTank* first = (IWaveTank*)waveTanksPlaceholder[0];
				const size_t bmpSize = first->GetSize() * first->GetSize() * sizeof(uint32_t);
				for (size_t i = 0; i < waveTanksPlaceholder.size(); i++) {
					IWaveTank* tank = (IWaveTank*)waveTanksPlaceholder[i];
					Handle<VulkanBuffer>& staging = waveStagingBufferPool[
					  renderer.GetCurrentFrameIndex() * waveTanksPlaceholder.size() + i];
					memcpy(staging->Map(), tank->GetBitmap(), bmpSize);
					staging->Unmap();
				}
				waveStagingFresh = true;
			}

			// Start wave simulations for the next frame
			for (size_t i = 0; i < waveTanksPlaceholder.size(); i++) {
				IWaveTank* tank = (IWaveTank*)waveTanksPlaceholder[i];
				switch (i) {
					case 0: tank->SetTimeStep(dt); break;
					case 1: tank->SetTimeStep(dt * 0.15704F / 0.08F); break;
					case 2: tank->SetTimeStep(dt * 0.02344F / 0.08F); break;
				}
				tank->Start();
			}
		}

		void VulkanWaterRenderer::UploadWaveTextures(VkCommandBuffer commandBuffer) {
			SPADES_MARK_FUNCTION();

			// Upload the wave data `UpdateSimulation` staged for this frame, if the
			// frame has a scene: without one the waves stand still and stay unseen.
			if (!waveTanksPlaceholder.empty() && waveStagingFresh) {
				waveStagingFresh = false;

				Handle<VulkanImage> targetImage = waveImageArray ? waveImageArray : waveImage;

				// Transition to TRANSFER_DST_OPTIMAL. The vertex shader reads the
				// waves too, at r_water 2 and above.
				targetImage->TransitionLayout(commandBuffer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
					VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
					VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
					VK_PIPELINE_STAGE_TRANSFER_BIT);

				// Upload each layer using pooled staging buffers
				for (size_t i = 0; i < waveTanksPlaceholder.size(); i++) {
					// This frame slot's staging for the layer
					Handle<VulkanBuffer>& staging = waveStagingBufferPool[
					  renderer.GetCurrentFrameIndex() * waveTanksPlaceholder.size() + i];

					if (waveTanksPlaceholder.size() == 1) {
						targetImage->CopyFromBuffer(commandBuffer, staging->GetBuffer());
					} else {
						targetImage->CopyFromBufferToLayer(commandBuffer, staging->GetBuffer(), static_cast<uint32_t>(i));
					}
				}

				// Generate mipmaps
				targetImage->GenerateMipmaps(commandBuffer);
			}

			// Update water color texture from map. Bail out if we don't have a
			// valid map yet — without this a dirty updateBitmap left over from
			// SetGameMap before resources existed would deref a stale pointer.
			if (!gameMap || !textureImage || bitmap.empty())
				return;

			bool fullUpdate = true;
			for (size_t i = 0; i < updateBitmap.size(); i++) {
				if (updateBitmap[i] == 0) {
					fullUpdate = false;
					break;
				}
			}

			// Keep staging buffers alive until submission completes
			std::vector<Handle<VulkanBuffer>> stagingBuffers;

			if (fullUpdate) {
				uint32_t* pixels = bitmap.data();
				bool modified = false;
				int x = 0, y = 0;
				for (int i = w * h; i > 0; i--) {
					uint32_t col = gameMap->GetColor(x, y, 63);

					x++;
					if (x == w) {
						x = 0;
						y++;
					}

					uint32_t lin = LinearizeColor(col);

					if (*pixels != lin)
						modified = true;
					else {
						pixels++;
						continue;
					}
					*(pixels++) = lin;
				}

				if (modified) {
					// Upload full bitmap via staging buffer
					size_t bmpSize = w * h * sizeof(uint32_t);
					Handle<VulkanBuffer> staging = Handle<VulkanBuffer>::New(
						device, bmpSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
						VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
					void* data = staging->Map();
					memcpy(data, bitmap.data(), bmpSize);
					staging->Unmap();
					renderer.QueueBufferForDeletion(staging); // Queue for deferred deletion

					textureImage->TransitionLayout(commandBuffer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
						VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
						VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

					textureImage->CopyFromBuffer(commandBuffer, staging->GetBuffer());

					textureImage->TransitionLayout(commandBuffer, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
						VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
						VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

				}

				for (size_t i = 0; i < updateBitmap.size(); i++)
					updateBitmap[i] = 0;
			} else {
				// Partial update - upload only changed regions
				bool hasPartialUpdates = false;

				for (size_t i = 0; i < updateBitmap.size(); i++) {
					if (updateBitmap[i] == 0) continue;

					int y = static_cast<int>(i / updateBitmapPitch);
					int x = static_cast<int>((i - y * updateBitmapPitch) * 32);

					uint32_t* pixels = bitmap.data() + x + y * w;
					bool modified = false;
					for (int j = 0; j < 32; j++) {
						if (x + j >= w) continue;
						uint32_t col = gameMap->GetColor(x + j, y, 63);
						uint32_t lin = LinearizeColor(col);

						if (pixels[j] != lin) modified = true;
						pixels[j] = lin;
					}

					if (modified) {
						Handle<VulkanBuffer> staging = Handle<VulkanBuffer>::New(
							device, 32 * sizeof(uint32_t), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
							VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
						void* data = staging->Map();
						memcpy(data, pixels, 32 * sizeof(uint32_t));
						staging->Unmap();
						renderer.QueueBufferForDeletion(staging); // Queue for deferred deletion

						if (!hasPartialUpdates) {
							textureImage->TransitionLayout(commandBuffer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
								VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
								VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
						}

						textureImage->CopyRegionFromBuffer(commandBuffer, staging->GetBuffer(),
							static_cast<uint32_t>(x), static_cast<uint32_t>(y), 32, 1);
						hasPartialUpdates = true;
					}

					updateBitmap[i] = 0;
				}

				if (hasPartialUpdates) {
					textureImage->TransitionLayout(commandBuffer, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
						VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
						VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
				}
			}
		}



	void VulkanWaterRenderer::CreateDescriptorPool() {
		// Create descriptor pool for water rendering (3 frames in flight)
		uint32_t frameCount = 3;
		// Water3: 6 samplers (screen, depth, main, waveArray, mirror, mirrorDepth)
		// Water2: 5 samplers (screen, depth, main, waveArray, mirror)
		// Water:  4 samplers (screen, depth, main, wave)
		uint32_t samplersPerFrame = (waterQuality >= 3) ? 6 : ((waterQuality >= 2) ? 5 : 4);
		std::vector<VkDescriptorPoolSize> poolSizes(2);
		poolSizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		poolSizes[0].descriptorCount = samplersPerFrame * frameCount;
		poolSizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		poolSizes[1].descriptorCount = 1 * frameCount; // 1 UBO per frame (WaterMatricesUBO only, WaterUBO is now push constants)

		VkDescriptorPoolCreateInfo poolInfo{};
		poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
		poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
		poolInfo.pPoolSizes = poolSizes.data();
		poolInfo.maxSets = frameCount;

		if (vkCreateDescriptorPool(device->GetDevice(), &poolInfo, nullptr, &descriptorPool) != VK_SUCCESS) {
			SPRaise("Failed to create water descriptor pool");
		}
	}

	void VulkanWaterRenderer::CreateUniformBuffers() {
		// Create uniform buffers for each frame in flight
		// Note: WaterUBO is now push constants for better performance
		uint32_t frameCount = 3;
		waterMatricesUBOs.resize(frameCount);

		// 5 mat4 + vec4 + float + 3*float pad = 5*64 + 16 + 4 + 12 = 352 bytes.
		// std140 lays out the trailing vec3 _pad0 with 16-byte alignment, so
		// round up to 368 to satisfy validation of the shader-side size.
		size_t waterMatricesUBOSize = 368;

		for (uint32_t i = 0; i < frameCount; i++) {
			waterMatricesUBOs[i] = Handle<VulkanBuffer>::New(device, waterMatricesUBOSize,
				VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
		}
	}

	void VulkanWaterRenderer::CreateDescriptorSets() {
		// Allocate descriptor sets (one per frame)
		uint32_t frameCount = 3;
		descriptorSets.resize(frameCount);

		std::vector<VkDescriptorSetLayout> layouts(frameCount, descriptorSetLayout);
		VkDescriptorSetAllocateInfo allocInfo{};
		allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
		allocInfo.descriptorPool = descriptorPool;
		allocInfo.descriptorSetCount = frameCount;
		allocInfo.pSetLayouts = layouts.data();

		if (vkAllocateDescriptorSets(device->GetDevice(), &allocInfo, descriptorSets.data()) != VK_SUCCESS) {
			SPRaise("Failed to allocate water descriptor sets");
		}

	// Pre-bind static descriptors now that the sets exist. Re-callable so the
	// map loading after the renderer (which (re)creates the color/wave images)
	// can rebind them — otherwise mainTexture stays unbound and water is black.
	RebindStaticTextures();
}

	void VulkanWaterRenderer::RebindStaticTextures() {
	if (descriptorSets.empty())
		return;
	for (uint32_t i = 0; i < descriptorSets.size(); i++) {
		std::vector<VkWriteDescriptorSet> staticWrites;
		std::vector<VkDescriptorImageInfo> imageInfos;  // Keep alive until vkUpdateDescriptorSets
		std::vector<VkDescriptorBufferInfo> bufferInfos; // Keep alive until vkUpdateDescriptorSets

		// Reserve space to prevent reallocation (which would invalidate pointers)
		imageInfos.reserve(3);    // max: textureImage + waveImage + spare
		bufferInfos.reserve(1);   // waterMatricesUBO

		// Binding 2: mainTexture (water color) - static
		if (textureImage) {
			imageInfos.push_back({});
			imageInfos.back().imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			imageInfos.back().imageView = textureImage->GetImageView();
			imageInfos.back().sampler = textureImage->GetSampler();

			VkWriteDescriptorSet mainTextureWrite{};
			mainTextureWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			mainTextureWrite.dstSet = descriptorSets[i];
			mainTextureWrite.dstBinding = 2;
			mainTextureWrite.dstArrayElement = 0;
			mainTextureWrite.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			mainTextureWrite.descriptorCount = 1;
			mainTextureWrite.pImageInfo = &imageInfos.back();
			staticWrites.push_back(mainTextureWrite);
		}

		// Binding 3/8: waveTexture or waveTextureArray - static
		Handle<VulkanImage> activeWaveImage = waveImageArray ? waveImageArray : waveImage;
		if (activeWaveImage) {
			imageInfos.push_back({});
			imageInfos.back().imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			imageInfos.back().imageView = activeWaveImage->GetImageView();
			imageInfos.back().sampler = activeWaveImage->GetSampler();

			// Binding 3 for single wave texture or array
			VkWriteDescriptorSet waveTextureWrite{};
			waveTextureWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			waveTextureWrite.dstSet = descriptorSets[i];
			waveTextureWrite.dstBinding = waveImageArray ? 8 : 3;
			waveTextureWrite.dstArrayElement = 0;
			waveTextureWrite.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			waveTextureWrite.descriptorCount = 1;
			waveTextureWrite.pImageInfo = &imageInfos.back();
			staticWrites.push_back(waveTextureWrite);
		}

		// Binding 5: WaterMatricesUBO - buffer is static per frame index
		if (waterMatricesUBOs[i]) {
			bufferInfos.push_back({});
			bufferInfos.back().buffer = waterMatricesUBOs[i]->GetBuffer();
			bufferInfos.back().offset = 0;
			bufferInfos.back().range = VK_WHOLE_SIZE;

			VkWriteDescriptorSet waterMatricesUBOWrite{};
			waterMatricesUBOWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			waterMatricesUBOWrite.dstSet = descriptorSets[i];
			waterMatricesUBOWrite.dstBinding = 5;
			waterMatricesUBOWrite.dstArrayElement = 0;
			waterMatricesUBOWrite.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
			waterMatricesUBOWrite.descriptorCount = 1;
			waterMatricesUBOWrite.pBufferInfo = &bufferInfos.back();
			staticWrites.push_back(waterMatricesUBOWrite);
		}

		if (!staticWrites.empty()) {
			vkUpdateDescriptorSets(device->GetDevice(),
			                       static_cast<uint32_t>(staticWrites.size()),
			                       staticWrites.data(), 0, nullptr);
		}
	}
}

void VulkanWaterRenderer::UpdateUniformBuffers(uint32_t frameIndex) {
		const client::SceneDefinition& sceneDef = renderer.GetSceneDef();
		float fogDist = renderer.GetFogDistance();
		Vector3 fogCol = renderer.GetFogColorForSolidPass();
		fogCol *= fogCol; // linearize

		Vector3 skyCol = renderer.GetFogColor();
		skyCol *= skyCol; // linearize

		float waterLevel = 63.0f;
		float waterRange = 128.0f;

		// Build model matrix (translate to view origin, scale by water range)
		Matrix4 modelMatrix = Matrix4::Translate(sceneDef.viewOrigin.x, sceneDef.viewOrigin.y, waterLevel);
		modelMatrix = modelMatrix * Matrix4::Scale(waterRange, waterRange, 1.0f);

		Matrix4 viewMatrix = renderer.GetViewMatrix();
		Matrix4 projectionViewMatrix = renderer.GetProjectionViewMatrix();

		// Update WaterMatricesUBO (binding 5). Keep all mat4 fields contiguous
		// at the top — std140 pads a trailing vec3 to 16 bytes while C++
		// doesn't, so inserting a mat4 after `_pad0` would silently shift
		// its offset between the two sides and the shader would sample
		// garbage in place of the matrix.
		struct WaterMatricesUBO {
			Matrix4 projectionViewModelMatrix;
			Matrix4 modelMatrix;
			Matrix4 viewModelMatrix;
			Matrix4 viewMatrix; // Added for Water3 SSR
			// PV (no model). Water2/3 use this with the displaced world-space
			// position so the model matrix isn't applied a second time.
			Matrix4 projectionViewMatrix;
			Vector4 viewOriginVector;
			float fogDistance;
			float _pad0[3];
		} waterMatricesData;

		// Water.vk.vs multiplies projectionViewModelMatrix by the local-space
		// vertex, so we keep that as PV*M. Water2/3 transform the vertex to
		// world space themselves and use projectionViewMatrix/viewMatrix.
		waterMatricesData.projectionViewModelMatrix = projectionViewMatrix * modelMatrix;
		waterMatricesData.modelMatrix = modelMatrix;
		waterMatricesData.viewModelMatrix = viewMatrix * modelMatrix;
		waterMatricesData.viewMatrix = viewMatrix;
		waterMatricesData.projectionViewMatrix = projectionViewMatrix;
		waterMatricesData.viewOriginVector = MakeVector4(sceneDef.viewOrigin.x, sceneDef.viewOrigin.y, sceneDef.viewOrigin.z, 0.0f);
		waterMatricesData.fogDistance = fogDist;

		void* data = waterMatricesUBOs[frameIndex]->Map();
		memcpy(data, &waterMatricesData, sizeof(waterMatricesData));
		waterMatricesUBOs[frameIndex]->Unmap();

		// Update push constants (replaces WaterUBO binding 4)
		waterPushConstants.fogColor = MakeVector4(fogCol.x, fogCol.y, fogCol.z, 0.0f);
		waterPushConstants.skyColor = MakeVector4(skyCol.x, skyCol.y, skyCol.z, 0.0f);
		waterPushConstants.zNearFar = MakeVector2(sceneDef.zNear, sceneDef.zFar);

		waterPushConstants.fovTan = MakeVector4(
			tanf(sceneDef.fovX * 0.5f),
			-tanf(sceneDef.fovY * 0.5f),
			-tanf(sceneDef.fovX * 0.5f),
			tanf(sceneDef.fovY * 0.5f)
		);

		// Calculate water plane in view coordinates
		Matrix4 waterModelView = viewMatrix * modelMatrix;
		Vector3 planeNormal = waterModelView.GetAxis(2);
		float planeD = -Vector3::Dot(planeNormal, waterModelView.GetOrigin());
		waterPushConstants.waterPlane = MakeVector4(planeNormal.x, planeNormal.y, planeNormal.z, planeD);

		waterPushConstants.viewOriginVector = MakeVector4(sceneDef.viewOrigin.x, sceneDef.viewOrigin.y, sceneDef.viewOrigin.z, 0.0f);
		waterPushConstants.displaceScale = MakeVector2(1.0f / tanf(sceneDef.fovX * 0.5f), 1.0f / tanf(sceneDef.fovY * 0.5f));

		Vector3 sunDir = renderer.GetSunDirection();
		waterPushConstants.sunDirection = MakeVector4(sunDir.x, sunDir.y, sunDir.z, 0.0f);
	}

	void VulkanWaterRenderer::CleanupDescriptorResources() {
		VkDevice vkDevice = device->GetDevice();

		if (descriptorPool != VK_NULL_HANDLE) {
			vkDestroyDescriptorPool(vkDevice, descriptorPool, nullptr);
			descriptorPool = VK_NULL_HANDLE;
		}

		waterMatricesUBOs.clear();
		descriptorSets.clear();

		if (waterPipeline != VK_NULL_HANDLE) {
			vkDestroyPipeline(vkDevice, waterPipeline, nullptr);
			waterPipeline = VK_NULL_HANDLE;
		}
		if (pipelineLayout != VK_NULL_HANDLE) {
			vkDestroyPipelineLayout(vkDevice, pipelineLayout, nullptr);
			pipelineLayout = VK_NULL_HANDLE;
		}
		if (descriptorSetLayout != VK_NULL_HANDLE) {
			vkDestroyDescriptorSetLayout(vkDevice, descriptorSetLayout, nullptr);
			descriptorSetLayout = VK_NULL_HANDLE;
		}
	}

	} // namespace draw
} // namespace spades
