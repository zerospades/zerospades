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
 along with ZeroSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

#include "ServerListFetch.h"

#include <cstddef>
#include <functional>
#include <memory>

#include <curl/curl.h>

#include <Core/Debug.h>
#include <Core/Exception.h>
#include <Core/Thread.h>
#include <Gui/ServerListMerge.h>
#include <Gui/ServerLists.h>
#include <ZeroSpades.h>

namespace spades {
	namespace gui {
		namespace {
			struct CURLEasyDeleter {
				void operator()(CURL* ptr) const { curl_easy_cleanup(ptr); }
			};

			struct CURLMultiDeleter {
				void operator()(CURLM* ptr) const { curl_multi_cleanup(ptr); }
			};

			// A list can take this long in all, so a dead or trickling one only
			// leaves itself out instead of holding up the others.
			constexpr long kConnectTimeoutSeconds = 5;
			constexpr long kTotalTimeoutSeconds = 10;

			// About ten times the largest list today (Build and Shoot's, 8246 bytes on
			// 2026-11-24); a larger response is cut off rather than held in memory.
			constexpr std::size_t kMaxListBytes = 85 * 1024;

			/** One server list being downloaded. */
			struct Source {
				std::string url;
				std::string body;
				std::unique_ptr<CURL, CURLEasyDeleter> handle;
				CURLcode result = CURLE_OK;
				bool done = false;
				bool tooLarge = false;
			};

			/**
			 * Detaches every transfer from the group before the group is freed,
			 * as libcurl requires, including when an error cuts the fetch short.
			 */
			struct MultiGuard {
				std::unique_ptr<CURLM, CURLMultiDeleter> multi;
				std::vector<CURL*> added;
				~MultiGuard() {
					for (CURL* h : added)
						curl_multi_remove_handle(multi.get(), h);
				}
			};

			size_t Write(void* ptr, size_t size, size_t nmemb, Source* source) {
				size_t numBytes = size * nmemb;
				if (numBytes > kMaxListBytes - source->body.size()) {
					// Returning less than given aborts the transfer.
					source->tooLarge = true;
					return 0;
				}
				source->body.append(reinterpret_cast<char*>(ptr), numBytes);
				return numBytes;
			}

			/** Downloads every source, and calls `finished` with each as soon as
			 *  its transfer ends, well or not. Gives up once `stop` is set. */
			void FetchAll(std::vector<std::unique_ptr<Source>>& sources,
			              const std::function<void(Source&)>& finished,
			              const std::atomic<bool>* stop) {
				MultiGuard guard;
				guard.multi.reset(curl_multi_init());
				CURLM* multi = guard.multi.get();
				if (!multi)
					SPRaise("Failed to create cURL object.");

				size_t (*writeCallback)(void*, size_t, size_t, Source*) = &Write;
				for (auto& source : sources) {
					source->handle.reset(curl_easy_init());
					if (!source->handle)
						SPRaise("Failed to create cURL object.");
					CURL* h = source->handle.get();
					curl_easy_setopt(h, CURLOPT_USERAGENT, PACKAGE_STRING);
					curl_easy_setopt(h, CURLOPT_URL, source->url.c_str());
					curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, writeCallback);
					curl_easy_setopt(h, CURLOPT_WRITEDATA, source.get());
					curl_easy_setopt(h, CURLOPT_PRIVATE, source.get());
					curl_easy_setopt(h, CURLOPT_FAILONERROR, 1L);
					// Redirects are not followed and only HTTP(S) is spoken: a
					// list is untrusted, and may be served over plain HTTP.
#if LIBCURL_VERSION_NUM >= 0x075500 // 7.85.0
					curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http,https");
#else
					curl_easy_setopt(h, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
					curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
					curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, kConnectTimeoutSeconds);
					curl_easy_setopt(h, CURLOPT_TIMEOUT, kTotalTimeoutSeconds);
					if (curl_multi_add_handle(multi, h) != CURLM_OK)
						SPRaise("Failed to start a server list request.");
					guard.added.push_back(h);
				}

				int running = 0;
				do {
					CURLMcode mc = curl_multi_perform(multi, &running);
					if (mc != CURLM_OK)
						SPRaise("HTTP request error (%s).", curl_multi_strerror(mc));

					int queued = 0;
					while (CURLMsg* msg = curl_multi_info_read(multi, &queued)) {
						if (msg->msg != CURLMSG_DONE)
							continue;
						Source* source = nullptr;
						curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &source);
						if (source && !source->done) {
							source->result = msg->data.result;
							source->done = true;
							finished(*source);
						}
					}

					if (running) {
						// Short, so that `stop` is seen soon.
						mc = curl_multi_wait(multi, nullptr, 0, 100, nullptr);
						if (mc != CURLM_OK)
							SPRaise("HTTP request error (%s).", curl_multi_strerror(mc));
					}
				} while (running && !(stop && *stop));
			}

			void Record(const std::string& url, ServerListStatus::State state, int servers = 0) {
				ServerListStatus status;
				status.state = state;
				status.servers = servers;
				SetServerListStatus(url, status);
			}

			/** What `source` gave, once its transfer has ended or been given
			 *  up, with its status recorded. */
			ServerListDownload Read(const Source& source) {
				ServerListDownload download;
				download.url = source.url;
				// Whether the trouble is with reaching the list, or with what is
				// there in its place.
				bool reached = true;
				Json::Reader reader;
				if (!source.done) {
					download.error = "HTTP request error (transfer did not finish).";
					reached = false;
				} else if (source.tooLarge) {
					download.error = "Server list response is too large.";
				} else if (source.result != CURLE_OK) {
					download.error = std::string("HTTP request error (") +
					                 curl_easy_strerror(source.result) + ").";
					// The host answered, with an error: nothing of a list is there.
					reached = source.result == CURLE_HTTP_RETURNED_ERROR;
				}
				// The bundled jsoncpp parses by recursion, with no depth limit:
				// deep nesting would overflow this thread's stack.
				else if (!ServerListNestingWithin(source.body, kMaxServerListNesting)) {
					download.error = "Invalid server list response (nested too deeply).";
				}
				// The bundled jsoncpp also calls null an array.
				else if (!reader.parse(source.body, download.servers, false) ||
				         download.servers.type() != Json::arrayValue) {
					download.error = "Invalid server list response.";
				}

				if (!download.error.empty()) {
					download.servers = Json::Value();
					SPLog("[!] Server list %s failed: %s", download.url.c_str(),
					      download.error.c_str());
					Record(download.url, reached ? ServerListStatus::State::Invalid
					                             : ServerListStatus::State::Unreachable);
				} else {
					SPLog("Server list %s: %u servers", download.url.c_str(),
					      static_cast<unsigned>(download.servers.size()));
					Record(download.url, ServerListStatus::State::Working,
					       static_cast<int>(download.servers.size()));
				}
				return download;
			}

			/** Downloads one list for its status alone, then is done with. */
			class Check final : public Thread {
				const std::string url;

			public:
				explicit Check(std::string url) : url(std::move(url)) {}

				void Run() override {
					try {
						DownloadServerLists({url});
					} catch (const std::exception& ex) {
						// The download records the status before it throws.
						SPLog("[!] Server list %s could not be checked: %s", url.c_str(),
						      ex.what());
					}
				}
			};
		} // namespace

		std::vector<ServerListDownload>
		DownloadServerLists(const std::vector<std::string>& urls,
		                    const std::function<void(std::size_t, const ServerListDownload&)>& arrived,
		                    const std::atomic<bool>* stop) {
			std::vector<std::unique_ptr<Source>> sources;
			for (const std::string& url : urls) {
				sources.emplace_back(new Source());
				sources.back()->url = url;
			}

			std::vector<ServerListDownload> downloads(sources.size());
			const auto read = [&](Source& source) {
				std::size_t index = 0;
				while (sources[index].get() != &source)
					index++;
				downloads[index] = Read(source);
				if (arrived)
					arrived(index, downloads[index]);
			};

			try {
				FetchAll(sources, read, stop);
			} catch (...) {
				for (const auto& source : sources) {
					if (!source->done)
						Record(source->url, ServerListStatus::State::Unreachable);
				}
				throw;
			}

			if (stop && *stop)
				return downloads;

			// A transfer that never ended gave nothing.
			for (auto& source : sources) {
				if (!source->done)
					read(*source);
			}
			return downloads;
		}

		void CheckServerList(const std::string& url) {
			if (GetServerListStatus(url).state == ServerListStatus::State::Checking)
				return;
			Record(url, ServerListStatus::State::Checking);
			Check* check = new Check(url);
			check->Start();
			check->MarkForAutoDeletion();
		}
	} // namespace gui
} // namespace spades
