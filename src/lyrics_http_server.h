#pragma once
#include "lyrics_shared_state.h"
#include <atomic>
#include <functional>
#include <map>

struct mg_context;
struct mg_connection;

namespace lyrics_sharing
{
    struct Asset
    {
        std::string mime, body;
    };
    struct ServerConfig
    {
        uint16_t port = 27636; // Zero is reserved for isolated integration tests.
        std::string token;
        std::vector<std::string> origins;
        std::map<std::string, Asset> assets;
    };
    bool valid_origin(std::string_view origin);
    std::optional<std::vector<std::string>> parse_origins(std::string_view text);

    // Contains no foobar2000 calls. Lifecycle runs on the administrative worker.
    class HttpServer
    {
    public:
        using ClientsChanged = std::function<void(size_t, uint64_t)>;
        HttpServer(std::shared_ptr<Model> model, ServerConfig config, ClientsChanged changed = {});
        ~HttpServer();
        bool start();
        void stop();
        uint16_t port() const
        {
            return m_port.load();
        }
        size_t clients() const
        {
            return m_clients.load();
        }
        std::string error() const
        {
            return m_error;
        }

    private:
        static int request(mg_connection* connection);
        int handle(mg_connection* connection);
        bool write(mg_connection*, std::string_view bytes);
        bool response(mg_connection*,
                      int status,
                      std::string_view mime,
                      std::string_view body,
                      std::string_view origin,
                      std::string_view extra = {},
                      bool head = false);
        bool chunk(mg_connection*, std::string_view bytes);
        int stream(mg_connection*, std::string_view origin);
        bool authenticate(mg_connection*, bool stream) const;
        bool admit();
        void release(bool active);
        std::shared_ptr<Model> m_model;
        ServerConfig m_config;
        ClientsChanged m_changed;
        mg_context* m_context = nullptr;
        std::atomic<uint16_t> m_port = 0;
        std::string m_error;
        std::atomic<bool> m_stopping = false;
        std::atomic<size_t> m_clients = 0;
        std::mutex m_client_mutex;
        uint64_t m_client_version = 0;
        size_t m_slots = 0;
        bool m_library = false;
    };
}
