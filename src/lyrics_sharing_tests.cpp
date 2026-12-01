#include "stdafx.h"
#include "mvtf/mvtf.h"
#if MVTF_TESTS_ENABLED
#include "cJSON.h"
#include "lyrics_http_server.h"
#include "parsers.h"
#include "resource.h"
#define CURL_STATICLIB
#include "curl/curl.h"
#include <cmath>
#include <objidl.h>
#include <thread>
#include <tuple>
#include <wincodec.h>
#include <winsock2.h>
#include <wrl/client.h>
#include <ws2tcpip.h>

namespace lyrics_sharing
{
    namespace
    {
        struct Reply
        {
            long code = 0;
            std::string body;
        };
        size_t receive(char* bytes, size_t size, size_t count, void* user)
        {
            static_cast<std::string*>(user)->append(bytes, size * count);
            return size * count;
        }
        Reply get(uint16_t port, std::string path, std::vector<std::string> headers = {}, const char* method = "GET")
        {
            Reply result;
            auto* curl = curl_easy_init();
            if(!curl) return result;
            const auto url = "http://127.0.0.1:" + std::to_string(port) + path;
            curl_slist* list = nullptr;
            for(const auto& header : headers)
                list = curl_slist_append(list, header.c_str());
            curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
            curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
            curl_easy_setopt(curl, CURLOPT_PROXY, "");
            curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 2000L);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &result.body);
            curl_easy_perform(curl);
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result.code);
            curl_slist_free_all(list);
            curl_easy_cleanup(curl);
            return result;
        }
        bool until(const std::function<bool()>& condition, double timeout = 2500)
        {
            const double started = clock_ms();
            while(clock_ms() - started < timeout)
            {
                if(condition()) return true;
                Sleep(10);
            }
            return condition();
        }
        class Reader
        {
        public:
            Reader(uint16_t port, const std::string& token, std::string last_id = {})
            {
                m_thread = std::thread(
                    [this, port, token, last_id]
                    {
                        auto* curl = curl_easy_init();
                        const auto url = "http://127.0.0.1:" + std::to_string(port)
                                         + "/v1/events?access_token=" + token;
                        curl_slist* headers = nullptr;
                        if(!last_id.empty())
                            headers = curl_slist_append(headers, ("Last-Event-ID: " + last_id).c_str());
                        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
                        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
                        curl_easy_setopt(curl, CURLOPT_PROXY, "");
                        curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
                        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 10000L);
                        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &Reader::data);
                        curl_easy_setopt(curl, CURLOPT_WRITEDATA, this);
                        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &Reader::progress);
                        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, this);
                        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
                        curl_easy_perform(curl);
                        curl_slist_free_all(headers);
                        curl_easy_cleanup(curl);
                    });
            }
            ~Reader()
            {
                m_stop = true;
                if(m_thread.joinable()) m_thread.join();
            }
            bool contains(std::string_view text)
            {
                std::lock_guard lock(m_mutex);
                return m_body.find(text) != std::string::npos;
            }

        private:
            static size_t data(char* bytes, size_t size, size_t count, void* user)
            {
                auto* self = static_cast<Reader*>(user);
                std::lock_guard lock(self->m_mutex);
                self->m_body.append(bytes, size * count);
                return self->m_stop ? 0 : size * count;
            }
            static int progress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
            {
                return static_cast<Reader*>(user)->m_stop ? 1 : 0;
            }
            std::atomic<bool> m_stop = false;
            std::thread m_thread;
            std::mutex m_mutex;
            std::string m_body;
        };
        ServerConfig config()
        {
            ServerConfig value;
            value.port = 0;
            value.token = std::string(64, 'a');
            value.origins = { "https://example.com" };
            value.assets.emplace("/overlay", Asset { "text/html", "<!doctype html>test" });
            return value;
        }
    }
    MVTF_TEST(sharing_http_authentication_routes_origins_and_passive_reads)
    {
        auto model = std::make_shared<Model>("test");
        std::atomic<size_t> clients = 0;
        auto options = config();
        const auto credential = "Authorization: Bearer " + options.token;
        HttpServer server(model, options, [&](size_t count, uint64_t) { clients = count; });
        ASSERT(server.start());
        ASSERT(get(server.port(), "/v1/current-lyrics").code == 401);
        ASSERT(get(server.port(), "/v1/current-lyrics?access_token=" + options.token).code == 401);
        ASSERT(get(server.port(), "/v1/current-lyrics", { credential }).code == 200);
        ASSERT(get(server.port(), "/v1/current-lyrics", { credential, "Origin: https://evil.example" }).code == 403);
        ASSERT(get(server.port(), "/v1/current-lyrics", { credential, "Origin: https://example.com" }).code == 200);
        ASSERT(get(server.port(), "/v1/current-lyrics", { credential, "Host: evil.example" }).code == 403);
        ASSERT(get(server.port(), "/v1/current-lyrics", { credential }, "POST").code == 405);
        ASSERT(get(server.port(), "/v1/current-lyrics", { credential, "Content-Length: 1" }).code == 400);
        const auto oversized_header = get(server.port(),
                                          "/v1/playback",
                                          { credential, "X-Test: " + std::string(17000, 'a') });
        ASSERT(oversized_header.code >= 400 && oversized_header.body.find("invalid_request") != std::string::npos);
        ASSERT(get(server.port(),
                   "/v1/current-lyrics",
                   { "Origin: https://example.com",
                     "Access-Control-Request-Method: GET",
                     "Access-Control-Request-Headers: authorization,last-event-id" },
                   "OPTIONS")
                   .code
               == 204);
        ASSERT(get(server.port(), "/v1/current-lyrics.lrc", { credential }).code == 204);
        ASSERT(get(server.port(), "/overlay").code == 200);
        ASSERT(get(server.port(), "/missing").code == 404);
        ASSERT(clients == 0);
        HttpServer conflict(model, ServerConfig { server.port(), options.token, {}, {} });
        ASSERT(!conflict.start());
    }
    MVTF_TEST(sharing_sse_snapshots_playback_reconnect_and_shutdown)
    {
        auto model = std::make_shared<Model>("test");
        model->begin_track({ "artist", "first", "", {} }, false, 5, 0, false, clock_ms());
        model->publish(std::make_shared<LyricData>(parsers::lrc::parse({}, "[00:01.00]日\n[kana:1ひ]")));
        const auto options = config();
        HttpServer server(model, options);
        ASSERT(server.start());
        {
            Reader reader(server.port(), options.token);
            ASSERT(until([&] { return reader.contains("event: snapshot") && server.clients() == 1; }));
            ASSERT(reader.contains("ひ"));
            const double paused_at = clock_ms();
            model->sample("paused", 9, clock_ms());
            ASSERT(until([&] { return reader.contains("event: playback") && reader.contains("paused"); }));
            printf("Sharing pause delivery: %.1f ms\n", clock_ms() - paused_at);
            ASSERT(clock_ms() - paused_at < 250);
            model->sample("playing", 17, clock_ms());
            ASSERT(until([&] { return reader.contains("\"position_seconds\":17"); }));
            model->begin_track({ "artist", "second", "", {} }, false, 0, 0, false, clock_ms());
            ASSERT(until([&] { return reader.contains("second"); }));
        }
        ASSERT(until([&] { return server.clients() == 0; }));
        Reader reconnect(server.port(), options.token, "test:1");
        ASSERT(until([&] { return reconnect.contains("event: snapshot") && reconnect.contains("second"); }));
        model->stop(clock_ms());
        ASSERT(until([&] { return reconnect.contains("\"track_id\":null"); }));
        const auto before = clock_ms();
        server.stop();
        printf("Sharing SSE shutdown: %.1f ms\n", clock_ms() - before);
        ASSERT(clock_ms() - before < 2000);
        ASSERT(server.clients() == 0);
    }
    MVTF_TEST(sharing_subscriber_limit_keeps_http_capacity)
    {
        auto model = std::make_shared<Model>("test");
        const auto options = config();
        HttpServer server(model, options);
        ASSERT(server.start());
        std::vector<std::unique_ptr<Reader>> readers;
        for(size_t i = 0; i < 8; ++i)
            readers.push_back(std::make_unique<Reader>(server.port(), options.token));
        ASSERT(until([&] { return server.clients() == 8; }));
        ASSERT(get(server.port(), "/v1/events?access_token=" + options.token).code == 503);
        ASSERT(get(server.port(), "/v1/playback", { "Authorization: Bearer " + options.token }).code == 200);
        const auto before = clock_ms();
        server.stop();
        printf("Sharing eight-subscriber shutdown: %.1f ms\n", clock_ms() - before);
        ASSERT(clock_ms() - before < 2000);
    }
    MVTF_TEST(sharing_origin_validation)
    {
        ASSERT(parse_origins("https://example.com\r\nhttp://127.0.0.1:1234"));
        ASSERT(!parse_origins("*"));
        ASSERT(!parse_origins("null"));
        ASSERT(!parse_origins("https://example.com/path"));
        ASSERT(!parse_origins("https://user@example.com"));
        ASSERT(!parse_origins("https://example.com:abc"));
        ASSERT(!parse_origins("https://example.com:65536"));
        ASSERT(!parse_origins("https://example..com"));
        ASSERT(parse_origins("https://[::1]:1234"));
        ASSERT(!parse_origins("https://[bad-ip]"));
    }
    MVTF_TEST(sharing_embedded_demo_assets)
    {
        auto model = std::make_shared<Model>("preview");
        auto options = config();
        HMODULE module = nullptr;
        ASSERT(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  reinterpret_cast<LPCWSTR>(&sharing_embedded_demo_assets),
                                  &module));
        for(const auto& [path, id, mime] :
            { std::tuple { "/overlay", IDR_SHARING_OVERLAY, "text/html; charset=utf-8" },
              std::tuple { "/overlay.js", IDR_SHARING_OVERLAY_JS, "text/javascript; charset=utf-8" },
              std::tuple { "/overlay.css", IDR_SHARING_OVERLAY_CSS, "text/css; charset=utf-8" },
              std::tuple { "/client.js", IDR_SHARING_CLIENT_JS, "text/javascript; charset=utf-8" } })
        {
            const auto found = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
            ASSERT(found);
            const auto* bytes = static_cast<const char*>(LockResource(LoadResource(module, found)));
            ASSERT(bytes);
            options.assets.insert_or_assign(path, Asset { mime, std::string(bytes, SizeofResource(module, found)) });
        }
        HttpServer server(model, options);
        ASSERT(server.start());
        ASSERT(get(server.port(), "/overlay").body.find("/overlay.js") != std::string::npos);
        ASSERT(get(server.port(), "/client.js").body.find("class LyricsClient") != std::string::npos);
        // Optional bounded preview of the real backend and embedded assets, using synthetic playback.
        char preview[16] = {};
        if(GetEnvironmentVariableA("OPENLYRICS_SHARING_PREVIEW_MS", preview, sizeof(preview)))
        {
            model->begin_track({ "OpenLyrics test client", "Live lyrics sharing", "Synthetic playback", 30 },
                               false,
                               0,
                               0,
                               false,
                               clock_ms());
            model->publish(std::make_shared<LyricData>(
                parsers::lrc::parse({},
                                    "[00:01.00]First lyric block\n[00:03.00]日本語\n[00:03.00]Concurrent "
                                    "line\n[00:06.00]\n[00:08.00]Final block\n[kana:1に1ほん1ご]")));
            printf("Sharing preview port: %u (synthetic playback; fixed test credential)\n", server.port());
            fflush(stdout);
            const double started = clock_ms();
            const double duration = std::clamp(double(atoi(preview)), 0.0, 600000.0);
            while(clock_ms() - started < duration)
            {
                model->sample("playing", fmod((clock_ms() - started) / 1000, 30), clock_ms());
                Sleep(1000);
            }
        }
    }
    MVTF_TEST(sharing_stalled_reader_and_listener_replacement)
    {
        auto model = std::make_shared<Model>("test");
        model->begin_track({}, false, 0, 0, false, clock_ms());
        auto data = std::make_shared<LyricData>();
        data->lines.push_back({ std::tstring(1024 * 1024, _T('a')), DBL_MAX });
        model->publish(data);
        const auto old_document = std::weak_ptr<const Document>(model->snapshot().lyrics);
        auto options = config();
        HttpServer server(model, options);
        ASSERT(server.start());
        const auto port = server.port();
        WSADATA winsock = {};
        ASSERT(WSAStartup(MAKEWORD(2, 2), &winsock) == 0);
        struct Socket
        {
            SOCKET value = INVALID_SOCKET;
            ~Socket()
            {
                if(value != INVALID_SOCKET) closesocket(value);
                WSACleanup();
            }
        } socket { ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) };
        ASSERT(socket.value != INVALID_SOCKET);
        int receive_buffer = 1024;
        setsockopt(socket.value,
                   SOL_SOCKET,
                   SO_RCVBUF,
                   reinterpret_cast<const char*>(&receive_buffer),
                   sizeof(receive_buffer));
        sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ASSERT(connect(socket.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        const auto request = "GET /v1/events HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port)
                             + "\r\nAuthorization: Bearer " + options.token + "\r\n\r\n";
        ASSERT(send(socket.value, request.c_str(), int(request.size()), 0) == int(request.size()));
        ASSERT(until([&] { return server.clients() == 1; }));
        // The reader never drains the multi-megabyte snapshot. Playback still mutates immediately.
        const auto before_sample = clock_ms();
        model->sample("paused", 4, clock_ms());
        ASSERT(clock_ms() - before_sample < 100);
        model->clear("deleted");
        ASSERT(until([&] { return old_document.expired(); }));
        const auto before_stop = clock_ms();
        server.stop();
        printf("Sharing stalled-reader shutdown: %.1f ms\n", clock_ms() - before_stop);
        ASSERT(clock_ms() - before_stop < 2000);
        ASSERT(server.clients() == 0);
        options.port = port;
        options.token = std::string(64, 'b');
        HttpServer replacement(model, options);
        ASSERT(replacement.start());
        ASSERT(get(port, "/v1/playback", { "Authorization: Bearer " + std::string(64, 'a') }).code == 401);
        ASSERT(get(port, "/v1/playback", { "Authorization: Bearer " + options.token }).code == 200);
        replacement.stop();
        ASSERT(replacement.start());
        ASSERT(get(port, "/v1/playback", { "Authorization: Bearer " + options.token }).code == 200);
    }
    static std::string make_synthetic_png(UINT width, UINT height)
    {
        using Microsoft::WRL::ComPtr;
        const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool uninit = SUCCEEDED(com_hr);
        std::string result;
        do
        {
            ComPtr<IWICImagingFactory> factory;
            if(FAILED(CoCreateInstance(CLSID_WICImagingFactory,
                                       nullptr,
                                       CLSCTX_INPROC_SERVER,
                                       IID_IWICImagingFactory,
                                       reinterpret_cast<void**>(factory.GetAddressOf()))))
                break;
            std::vector<uint8_t> pixels(size_t(width) * size_t(height) * 4, 0xFF);
            for(UINT y = 0; y < height; ++y)
            {
                for(UINT x = 0; x < width; ++x)
                {
                    const size_t idx = (size_t(y) * width + x) * 4;
                    pixels[idx + 0] = uint8_t(x & 0xFF);
                    pixels[idx + 1] = uint8_t(y & 0xFF);
                    pixels[idx + 2] = 0x80;
                    pixels[idx + 3] = 0xFF;
                }
            }
            ComPtr<IWICBitmap> bitmap;
            if(FAILED(factory->CreateBitmapFromMemory(width,
                                                      height,
                                                      GUID_WICPixelFormat32bppBGRA,
                                                      width * 4,
                                                      UINT(pixels.size()),
                                                      pixels.data(),
                                                      bitmap.GetAddressOf())))
                break;
            ComPtr<IStream> stream;
            if(FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.GetAddressOf()))) break;
            ComPtr<IWICBitmapEncoder> encoder;
            if(FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf()))) break;
            if(FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) break;
            ComPtr<IWICBitmapFrameEncode> frame;
            if(FAILED(encoder->CreateNewFrame(frame.GetAddressOf(), nullptr))) break;
            if(FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(width, height))) break;
            WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
            if(FAILED(frame->SetPixelFormat(&pf))) break;
            if(FAILED(frame->WriteSource(bitmap.Get(), nullptr)) || FAILED(frame->Commit())
               || FAILED(encoder->Commit()))
                break;
            HGLOBAL hglobal = nullptr;
            STATSTG stat = {};
            if(FAILED(GetHGlobalFromStream(stream.Get(), &hglobal)) || FAILED(stream->Stat(&stat, STATFLAG_NONAME)))
                break;
            const void* locked = GlobalLock(hglobal);
            if(locked && stat.cbSize.QuadPart > 0)
            {
                result.assign(static_cast<const char*>(locked), size_t(stat.cbSize.QuadPart));
                GlobalUnlock(hglobal);
            }
        } while(false);
        if(uninit) CoUninitialize();
        return result;
    }
    static uint32_t read_be32(const std::string& bytes, size_t offset)
    {
        return (uint32_t(static_cast<unsigned char>(bytes[offset])) << 24)
               | (uint32_t(static_cast<unsigned char>(bytes[offset + 1])) << 16)
               | (uint32_t(static_cast<unsigned char>(bytes[offset + 2])) << 8)
               | uint32_t(static_cast<unsigned char>(bytes[offset + 3]));
    }
    MVTF_TEST(sharing_album_art_endpoints_scaling_and_reset)
    {
        auto model = std::make_shared<Model>("test");
        auto options = config();
        const auto credential = "Authorization: Bearer " + options.token;
        HttpServer server(model, options);
        ASSERT(server.start());

        ASSERT(get(server.port(), "/v1/album-art").code == 401);
        ASSERT(get(server.port(), "/v1/album-art", { credential }).code == 204);
        ASSERT(model->snapshot().json().find("\"artwork\":null") != std::string::npos);

        model->begin_track({ "Artist", "Song", "Album", 180 }, false, 0, 0, false, clock_ms());
        ASSERT(get(server.port(), "/v1/album-art", { credential }).code == 204);
        ASSERT(get(server.port(), "/v1/album-art?format=svg", { credential }).code == 400);
        ASSERT(get(server.port(), "/v1/album-art?format=png&max_size=16", { credential }).code == 400);

        const std::string png = make_synthetic_png(128, 64);
        ASSERT(!png.empty());
        {
            Reader reader(server.port(), options.token);
            ASSERT(until([&] { return reader.contains("event: snapshot"); }));
            ASSERT(model->set_artwork(png));
            ASSERT(!model->set_artwork(png)); // Identical artwork bytes are deduplicated.
            ASSERT(until([&] { return reader.contains("\"mime_type\":\"image/png\""); }));
        }

        const auto snap = model->snapshot();
        ASSERT(snap.artwork != nullptr);
        std::unique_ptr<cJSON, decltype(&cJSON_Delete)> parsed(cJSON_Parse(snap.json().c_str()), cJSON_Delete);
        const cJSON* art = cJSON_GetObjectItem(parsed.get(), "artwork");
        ASSERT(cJSON_IsTrue(cJSON_GetObjectItem(art, "available")));
        ASSERT(cJSON_GetObjectItem(art, "width")->valueint == 128);
        ASSERT(cJSON_GetObjectItem(art, "height")->valueint == 64);
        const std::string hash = cJSON_GetObjectItem(art, "hash")->valuestring;
        ASSERT(hash.size() == 64);

        const auto full = get(server.port(), "/v1/album-art", { credential });
        ASSERT(full.code == 200 && full.body == png);
        const auto head_reply = get(server.port(), "/v1/album-art", { credential }, "HEAD");
        ASSERT(head_reply.code == 200 && head_reply.body.empty());
        const auto not_modified = get(server.port(),
                                      "/v1/album-art",
                                      { credential, "If-None-Match: \"" + hash + "\"" });
        ASSERT(not_modified.code == 304 && not_modified.body.empty());

        const auto scaled = get(server.port(), "/v1/album-art?format=png&max_size=64", { credential });
        ASSERT(scaled.code == 200 && scaled.body.size() >= 24);
        ASSERT(read_be32(scaled.body, 16) == 64 && read_be32(scaled.body, 20) == 32);

        // Looping the same track preserves published artwork without resetting it to 204.
        model->begin_track({ "Artist", "Song", "Album", 180 }, false, 0, 0, false, clock_ms(), true);
        ASSERT(get(server.port(), "/v1/album-art", { credential }).code == 200);

        model->begin_track({ "Artist", "Next", "Album", 180 }, false, 0, 0, false, clock_ms());
        ASSERT(get(server.port(), "/v1/album-art", { credential }).code == 204);
        ASSERT(model->set_artwork(png));
        model->stop(clock_ms());
        ASSERT(get(server.port(), "/v1/album-art", { credential }).code == 204);
    }
}
#endif
