#include "stdafx.h"
#include "lyrics_sharing.h"
#include "current_lyrics.h"
#include "logging.h"
#include "lyrics_http_server.h"
#include "resource.h"
#include <bcrypt.h>
#include <thread>

namespace lyrics_sharing
{
    namespace
    {
        using Gate = SubscriptionGate;
        std::string resource(int id)
        {
            HMODULE module = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&resource),
                               &module);
            const auto found = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
            if(!found) return {};
            const auto loaded = LoadResource(module, found);
            const auto* bytes = static_cast<const char*>(LockResource(loaded));
            return bytes ? std::string(bytes, SizeofResource(module, found)) : std::string();
        }
        class Runtime
        {
        public:
            Runtime()
                : m_worker([this] { run(); })
            {
            }
            ~Runtime()
            {
                stop();
            }
            void configure(Settings config)
            {
                core_api::ensure_main_thread();
                current_lyrics::set_external_clients(0, true);
                const auto generation = m_gate->reconfigure();
                {
                    std::lock_guard lock(m_mutex);
                    m_pending = std::move(config);
                    m_generation = generation;
                    m_requested = true;
                    m_status = { m_pending.enabled ? "Starting" : "Stopping", {}, 0 };
                }
                m_changed.notify_all();
            }
            Status status() const
            {
                std::lock_guard lock(m_mutex);
                auto result = m_status;
                result.clients = m_server ? m_server->clients() : 0;
                return result;
            }
            void stop()
            {
                m_gate->alive = false;
                {
                    std::lock_guard lock(m_mutex);
                    m_quit = true;
                }
                m_changed.notify_all();
                if(m_worker.joinable()) m_worker.join();
            }

        private:
            void run()
            {
                for(;;)
                {
                    Settings config;
                    uint64_t generation;
                    std::shared_ptr<HttpServer> old;
                    bool quit;
                    {
                        std::unique_lock lock(m_mutex);
                        m_changed.wait(lock, [this] { return m_quit || m_requested; });
                        quit = m_quit;
                        config = m_pending;
                        generation = m_generation;
                        m_requested = false;
                        old = std::move(m_server);
                    }
                    if(old)
                    {
                        old->stop();
                        LOG_INFO("Lyrics sharing listener stopped");
                    }
                    if(quit) return;
                    if(!config.enabled)
                    {
                        std::lock_guard lock(m_mutex);
                        if(generation == m_generation) m_status = { "Disabled", {}, 0 };
                        continue;
                    }
                    ServerConfig options;
                    options.port = uint16_t(config.port);
                    options.token = config.token;
                    const auto origins = parse_origins(config.origins);
                    if(!origins || config.port < 1024 || config.port > 65535)
                    {
                        std::lock_guard lock(m_mutex);
                        if(generation == m_generation) m_status = { "Failed", "Invalid port or browser origin", 0 };
                        continue;
                    }
                    options.origins = *origins;
                    options.assets.emplace("/overlay",
                                           Asset { "text/html; charset=utf-8", resource(IDR_SHARING_OVERLAY) });
                    options.assets.emplace(
                        "/overlay.js",
                        Asset { "text/javascript; charset=utf-8", resource(IDR_SHARING_OVERLAY_JS) });
                    options.assets.emplace("/overlay.css",
                                           Asset { "text/css; charset=utf-8", resource(IDR_SHARING_OVERLAY_CSS) });
                    options.assets.emplace("/client.js",
                                           Asset { "text/javascript; charset=utf-8", resource(IDR_SHARING_CLIENT_JS) });
                    const std::weak_ptr<Gate> gate = m_gate;
                    auto next = std::make_shared<HttpServer>(current_lyrics::model(),
                                                             std::move(options),
                                                             [gate, generation](size_t count, uint64_t version)
                                                             {
                                                                 fb2k::inMainThread(
                                                                     [gate, generation, count, version]
                                                                     {
                                                                         const auto guard = gate.lock();
                                                                         if(!guard
                                                                            || !guard->accept(generation, version))
                                                                             return;
                                                                         current_lyrics::set_external_clients(count);
                                                                     });
                                                             });
                    const bool started = next->start();
                    bool obsolete;
                    {
                        std::lock_guard lock(m_mutex);
                        obsolete = m_quit || generation != m_generation;
                        if(!obsolete)
                        {
                            m_server = started ? next : nullptr;
                            m_status = { started ? "Listening" : "Failed", next->error(), 0 };
                        }
                    }
                    if(obsolete)
                        next->stop();
                    else if(started)
                    {
                        LOG_INFO("Lyrics sharing listening on loopback port %d", config.port);
                    }
                    else
                    {
                        LOG_WARN("Lyrics sharing listener failed on port %d", config.port);
                    }
                }
            }
            std::shared_ptr<Gate> m_gate = std::make_shared<Gate>();
            mutable std::mutex m_mutex;
            std::condition_variable m_changed;
            Settings m_pending;
            Status m_status;
            uint64_t m_generation = 0;
            bool m_requested = false, m_quit = false;
            std::shared_ptr<HttpServer> m_server;
            std::thread m_worker;
        };
        std::unique_ptr<Runtime> runtime;
    }
    std::string new_token()
    {
        unsigned char bytes[32] = {};
        if(BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return {};
        constexpr char hex[] = "0123456789abcdef";
        std::string result;
        for(const auto byte : bytes)
        {
            result += hex[byte >> 4];
            result += hex[byte & 15];
        }
        return result;
    }
    void initialize()
    {
        core_api::ensure_main_thread();
        auto config = settings();
        if(config.token.size() != 64)
        {
            config.token = new_token();
            save_settings(config);
        }
        runtime = std::make_unique<Runtime>();
        runtime->configure(config);
    }
    void apply_preferences()
    {
        core_api::ensure_main_thread();
        if(runtime) runtime->configure(settings());
    }
    Status status()
    {
        return runtime ? runtime->status() : Status {};
    }
    void shutdown()
    {
        core_api::ensure_main_thread();
        current_lyrics::set_external_clients(0, true);
        if(runtime)
        {
            runtime->stop();
            runtime.reset();
        }
    }
}
FB2K_RUN_ON_INIT(lyrics_sharing::initialize);
FB2K_RUN_ON_QUIT(lyrics_sharing::shutdown);
