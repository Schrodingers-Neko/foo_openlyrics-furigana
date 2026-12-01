#include "stdafx.h"
#include "lyrics_http_server.h"
#include "cJSON.h"
#include "civetweb.h"
#include "mvtf/mvtf.h"
#include <sstream>
#include <ws2tcpip.h>

namespace lyrics_sharing
{
    namespace
    {
        std::mutex library_mutex;
        std::string_view header(mg_connection* connection, const char* name)
        {
            const char* value = mg_get_header(connection, name);
            return value ? value : "";
        }
        const char* status_name(int status)
        {
            switch(status)
            {
                case 200: return "OK";
                case 204: return "No Content";
                case 304: return "Not Modified";
                case 400: return "Bad Request";
                case 401: return "Unauthorized";
                case 403: return "Forbidden";
                case 404: return "Not Found";
                case 405: return "Method Not Allowed";
                case 413: return "Payload Too Large";
                case 414: return "URI Too Long";
                case 431: return "Request Header Fields Too Large";
                case 503: return "Service Unavailable";
                default: return "Internal Server Error";
            }
        }
        bool equal_token(std::string_view a, std::string_view b)
        {
            if(a.size() != b.size()) return false;
            unsigned difference = 0;
            for(size_t i = 0; i < a.size(); ++i)
                difference |= unsigned(a[i]) ^ unsigned(b[i]);
            return difference == 0;
        }
        std::string error_json(const char* code)
        {
            return std::string("{\"error\":{\"code\":\"") + code + "\"}}";
        }
        bool parse_artwork_query(const char* query_string, bool& want_png, int& max_size)
        {
            want_png = false;
            max_size = 256;
            if(!query_string || !*query_string) return true;
            const size_t qlen = strlen(query_string);

            char format_buf[16] = {};
            const int format_len = mg_get_var(query_string, qlen, "format", format_buf, sizeof(format_buf));
            if(format_len == -2) return false;
            if(format_len >= 0)
            {
                const std::string_view fmt(format_buf, size_t(format_len));
                if(fmt == "png")
                    want_png = true;
                else if(fmt != "original")
                    return false;
            }

            char size_buf[16] = {};
            const int size_len = mg_get_var(query_string, qlen, "max_size", size_buf, sizeof(size_buf));
            if(size_len == -2) return false;
            if(size_len >= 0)
            {
                if(size_len == 0 || size_len > 4) return false;
                int parsed = 0;
                for(int i = 0; i < size_len; ++i)
                {
                    const unsigned char c = static_cast<unsigned char>(size_buf[i]);
                    if(c < '0' || c > '9') return false;
                    parsed = parsed * 10 + (c - '0');
                }
                if(parsed < min_artwork_max_size || parsed > default_artwork_max_size) return false;
                max_size = parsed;
            }
            return true;
        }
    }
    bool valid_origin(std::string_view origin)
    {
        const size_t prefix = origin.starts_with("https://") ? 8 : origin.starts_with("http://") ? 7 : 0;
        if(!prefix || origin.size() <= prefix || origin.size() > 2048) return false;
        const auto authority = origin.substr(prefix);
        if(authority.find_first_of("/@?#\\*\r\n\t ") != authority.npos) return false;
        for(const unsigned char c : authority)
            if(c < 33 || c > 126) return false;
        std::string_view hostname, port;
        if(authority.front() == '[')
        {
            const auto bracket = authority.find(']');
            if(bracket == authority.npos) return false;
            hostname = authority.substr(1, bracket - 1);
            IN6_ADDR address = {};
            if(InetPtonA(AF_INET6, std::string(hostname).c_str(), &address) != 1) return false;
            if(bracket + 1 < authority.size())
            {
                if(authority[bracket + 1] != ':') return false;
                port = authority.substr(bracket + 2);
                if(port.empty()) return false;
            }
        }
        else
        {
            const auto colon = authority.find(':');
            hostname = authority.substr(0, colon);
            if(hostname.empty() || hostname.size() > 253) return false;
            if(colon != authority.npos)
            {
                port = authority.substr(colon + 1);
                if(port.empty()) return false;
            }
            auto labels = hostname;
            while(!labels.empty())
            {
                const auto dot = labels.find('.');
                const auto label = labels.substr(0, dot);
                if(label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') return false;
                for(const unsigned char c : label)
                    if(!std::isalnum(c) && c != '-') return false;
                if(dot == labels.npos) break;
                labels.remove_prefix(dot + 1);
            }
        }
        if(!port.empty())
        {
            unsigned number = 0;
            if(port.size() > 5) return false;
            for(const unsigned char c : port)
            {
                if(c < '0' || c > '9') return false;
                number = number * 10 + c - '0';
            }
            if(number == 0 || number > 65535) return false;
        }
        return true;
    }
    std::optional<std::vector<std::string>> parse_origins(std::string_view text)
    {
        std::vector<std::string> result;
        if(text.size() > 16384) return {};
        while(!text.empty())
        {
            const auto end = text.find_first_of("\r\n");
            auto value = text.substr(0, end);
            while(!value.empty() && value.front() == ' ')
                value.remove_prefix(1);
            while(!value.empty() && value.back() == ' ')
                value.remove_suffix(1);
            if(!value.empty())
            {
                if(!valid_origin(value)) return {};
                if(std::find(result.begin(), result.end(), value) == result.end()) result.emplace_back(value);
            }
            if(end == text.npos) break;
            text.remove_prefix(end + 1);
        }
        return result;
    }
    HttpServer::HttpServer(std::shared_ptr<Model> model, ServerConfig config, ClientsChanged changed)
        : m_model(std::move(model))
        , m_config(std::move(config))
        , m_changed(std::move(changed))
    {
    }
    HttpServer::~HttpServer()
    {
        stop();
    }
    bool HttpServer::start()
    {
        if(m_context) return true;
        if(m_config.token.size() != 64)
        {
            m_error = "Invalid sharing credential";
            return false;
        }
        for(const auto& origin : m_config.origins)
            if(!valid_origin(origin))
            {
                m_error = "Invalid browser origin";
                return false;
            }
        m_stopping = false;
        {
            std::lock_guard lock(library_mutex);
            mg_init_library(0);
            m_library = true;
        }
        m_port = m_config.port;
        const std::string listen = "127.0.0.1:" + std::to_string(m_config.port);
        const char* options[] = { "listening_ports",
                                  listen.c_str(),
                                  "num_threads",
                                  "12",
                                  "connection_queue",
                                  "20",
                                  "request_timeout_ms",
                                  "1000",
                                  "max_request_size",
                                  "16384",
                                  "enable_keep_alive",
                                  "no",
                                  "keep_alive_timeout_ms",
                                  "0",
                                  "tcp_nodelay",
                                  "1",
                                  "linger_timeout_ms",
                                  "-1",
                                  "access_control_allow_origin",
                                  "",
                                  "access_control_allow_methods",
                                  "",
                                  "access_control_allow_headers",
                                  "",
                                  nullptr };
        mg_callbacks callbacks = {};
        callbacks.begin_request = request;
        callbacks.http_error = [](mg_connection* connection, int status, const char*)
        {
            auto* self = static_cast<HttpServer*>(mg_get_user_data(mg_get_context(connection)));
            self->response(connection, status, "application/json", error_json("invalid_request"), "");
            return 0;
        };
        callbacks.log_message = [](const mg_connection*, const char*)
        { return 1; }; // Never log credential-bearing URLs.
        m_context = mg_start(&callbacks, this, options);
        if(!m_context)
        {
            m_error = "Cannot start sharing on port " + std::to_string(m_config.port)
                      + ". Check whether the port is occupied.";
            {
                std::lock_guard lock(library_mutex);
                mg_exit_library();
                m_library = false;
            }
            return false;
        }
        mg_server_port ports[1] = {};
        if(mg_get_server_ports(m_context, 1, ports) != 1 || !ports[0].port)
        {
            m_error = "Cannot determine sharing port";
            stop();
            return false;
        }
        m_port = uint16_t(ports[0].port);
        return true;
    }
    void HttpServer::stop()
    {
        m_stopping = true;
        m_model->wake();
        if(m_context)
        {
            mg_stop(m_context);
            m_context = nullptr;
        }
        if(m_library)
        {
            std::lock_guard lock(library_mutex);
            mg_exit_library();
            m_library = false;
        }
    }
    int HttpServer::request(mg_connection* connection)
    {
        auto* self = static_cast<HttpServer*>(mg_get_user_data(mg_get_context(connection)));
        try
        {
            return self->handle(connection);
        }
        catch(...)
        {
            self->response(connection, 500, "application/json", error_json("internal_error"), "");
            return 500;
        }
    }
    bool HttpServer::write(mg_connection* connection, std::string_view bytes)
    {
        while(!bytes.empty() && !m_stopping)
        {
            const int written = mg_write(connection, bytes.data(), bytes.size());
            if(written <= 0) return false;
            bytes.remove_prefix(size_t(written));
        }
        return bytes.empty();
    }
    bool HttpServer::response(mg_connection* connection,
                              int status,
                              std::string_view mime,
                              std::string_view body,
                              std::string_view origin,
                              std::string_view extra,
                              bool head)
    {
        std::string headers = "HTTP/1.1 " + std::to_string(status) + " " + status_name(status) + "\r\n";
        if(status != 304)
        {
            headers += "Content-Type: " + std::string(mime) + "\r\nContent-Length: " + std::to_string(body.size())
                       + "\r\n";
        }
        headers += "Cache-Control: no-store\r\nConnection: close\r\nX-Content-Type-Options: "
                   "nosniff\r\nReferrer-Policy: no-referrer\r\n";
        if(!origin.empty())
        {
            headers += "Access-Control-Allow-Origin: " + std::string(origin) + "\r\nVary: Origin\r\n";
            headers += "Access-Control-Expose-Headers: X-OpenLyrics-Instance-Id, X-OpenLyrics-Track-Id, "
                       "X-OpenLyrics-Revision, X-OpenLyrics-Artwork-Revision, X-OpenLyrics-Status, ETag\r\n";
        }
        headers += extra;
        headers += "\r\n";
        return write(connection, headers) && (head || write(connection, body));
    }
    bool HttpServer::authenticate(mg_connection* connection, bool stream) const
    {
        const auto auth = header(connection, "Authorization");
        if(auth.starts_with("Bearer ")) return equal_token(auth.substr(7), m_config.token);
        if(stream)
        {
            const auto* request = mg_get_request_info(connection);
            if(request->query_string)
            {
                char token[66] = {};
                if(mg_get_var(request->query_string,
                              strlen(request->query_string),
                              "access_token",
                              token,
                              sizeof(token))
                   == 64)
                    return equal_token(token, m_config.token);
            }
        }
        return false;
    }
    bool HttpServer::admit()
    {
        std::lock_guard lock(m_client_mutex);
        if(m_stopping || m_slots >= 8) return false;
        ++m_slots;
        return true;
    }
    void HttpServer::release(bool active)
    {
        std::lock_guard lock(m_client_mutex);
        --m_slots;
        if(active)
        {
            const size_t clients = --m_clients;
            if(m_changed) m_changed(clients, ++m_client_version);
        }
    }
    bool HttpServer::chunk(mg_connection* connection, std::string_view bytes)
    {
        std::ostringstream length;
        length << std::hex << bytes.size() << "\r\n";
        return write(connection, length.str()) && write(connection, bytes) && write(connection, "\r\n");
    }
    int HttpServer::stream(mg_connection* connection, std::string_view origin)
    {
        if(!admit())
        {
            response(connection, 503, "application/json", error_json("subscriber_limit"), origin);
            return 503;
        }
        struct Lease
        {
            HttpServer* server;
            bool active = false;
            ~Lease()
            {
                server->release(active);
            }
        } lease { this };
        std::string headers = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream; charset=utf-8\r\n";
        headers += "Cache-Control: no-store\r\nConnection: close\r\nTransfer-Encoding: chunked\r\nReferrer-Policy: "
                   "no-referrer\r\n";
        if(!origin.empty()) headers += "Access-Control-Allow-Origin: " + std::string(origin) + "\r\nVary: Origin\r\n";
        headers += "\r\n";
        if(!write(connection, headers) || !chunk(connection, "retry: 1000\n\n")) return 200;
        {
            std::lock_guard lock(m_client_mutex);
            lease.active = true;
            const auto clients = ++m_clients;
            if(m_changed) m_changed(clients, ++m_client_version);
        }
        uint64_t sequence = UINT64_MAX, revision = UINT64_MAX;
        double heartbeat = clock_ms();
        while(!m_stopping)
        {
            auto state = m_model->wait(sequence, std::chrono::milliseconds(250));
            if(m_stopping) break;
            if(state.sequence != sequence)
            {
                const bool full = state.revision != revision;
                const std::string event = "id: " + state.instance_id + ":" + std::to_string(state.sequence)
                                          + "\nevent: " + (full ? "snapshot" : "playback")
                                          + "\ndata: " + state.json(!full) + "\n\n";
                // Network I/O may stall. Retain only the bounded serialized bytes, not an old lyric document or art.
                state.lyrics.reset();
                state.artwork.reset();
                if(!chunk(connection, event)) break;
                sequence = state.sequence;
                revision = state.revision;
                heartbeat = clock_ms();
            }
            else if(clock_ms() - heartbeat >= 1000)
            {
                if(!chunk(connection, ": heartbeat\n\n")) break;
                heartbeat = clock_ms();
            }
        }
        return 200;
    }
    int HttpServer::handle(mg_connection* connection)
    {
        const auto* request = mg_get_request_info(connection);
        const std::string_view method = request->request_method ? request->request_method : "";
        const std::string_view path = request->local_uri ? request->local_uri : "";
        const auto origin = header(connection, "Origin");
        auto error = [&](int code, const char* name, std::string_view allowed_origin = "")
        {
            response(connection, code, "application/json", error_json(name), allowed_origin);
            return code;
        };
        const std::string host = "127.0.0.1:" + std::to_string(m_port.load());
        // m_port is initialized before legitimate clients receive the endpoint.
        if(header(connection, "Host") != host) return error(403, "invalid_host");
        if(!origin.empty() && origin != "http://" + host
           && std::find(m_config.origins.begin(), m_config.origins.end(), origin) == m_config.origins.end())
            return error(403, "origin_not_allowed");
        if(request->content_length > 0 || !header(connection, "Transfer-Encoding").empty())
            return error(400, "request_body_not_allowed", origin);
        const bool api = path.starts_with("/v1/");
        if(method == "OPTIONS" && api)
        {
            const auto desired = header(connection, "Access-Control-Request-Method");
            if(desired != "GET" && desired != "HEAD") return error(405, "method_not_allowed", origin);
            const auto requested_headers = header(connection, "Access-Control-Request-Headers");
            std::string lowered(requested_headers);
            std::transform(lowered.begin(),
                           lowered.end(),
                           lowered.begin(),
                           [](unsigned char c) { return char(std::tolower(c)); });
            while(!lowered.empty())
            {
                const auto separator = lowered.find(',');
                auto name = std::string_view(lowered).substr(0, separator);
                while(!name.empty() && name.front() == ' ')
                    name.remove_prefix(1);
                while(!name.empty() && name.back() == ' ')
                    name.remove_suffix(1);
                if(name != "authorization" && name != "last-event-id") return error(403, "header_not_allowed", origin);
                if(separator == lowered.npos) break;
                lowered.erase(0, separator + 1);
            }
            response(connection,
                     204,
                     "application/json",
                     "",
                     origin,
                     "Access-Control-Allow-Methods: GET, HEAD, OPTIONS\r\nAccess-Control-Allow-Headers: Authorization, "
                     "Last-Event-ID\r\n");
            return 204;
        }
        if(method != "GET" && method != "HEAD") return error(405, "method_not_allowed", origin);
        if(api && !authenticate(connection, path == "/v1/events")) return error(401, "unauthorized", origin);
        if(path == "/v1/events")
        {
            if(method != "GET") return error(405, "method_not_allowed", origin);
            if(m_clients >= 8) return error(503, "subscriber_limit", origin);
            return stream(connection, origin);
        }
        if(path == "/v1/current-lyrics" || path == "/v1/playback")
        {
            const auto body = m_model->snapshot().json(path == "/v1/playback");
            response(connection,
                     200,
                     "application/json; charset=utf-8",
                     body,
                     origin,
                     {},
                     method == "HEAD");
            return 200;
        }
        if(path == "/v1/current-lyrics.lrc")
        {
            auto state = m_model->snapshot();
            const auto& document = state.lyrics->encoded();
            const bool ready = state.track && state.lyrics->status == "ready" && !document.oversized;
            std::string extra = "X-OpenLyrics-Instance-Id: " + state.instance_id
                                + "\r\nX-OpenLyrics-Revision: " + std::to_string(state.revision);
            extra += "\r\nX-OpenLyrics-Status: "
                     + (document.oversized ? std::string("unavailable") : state.lyrics->status) + "\r\n";
            if(state.track) extra += "X-OpenLyrics-Track-Id: " + state.track_id() + "\r\n";
            const std::string body = ready ? document.lrc : "";
            state.lyrics.reset();
            state.artwork.reset();
            response(connection,
                     ready ? 200 : 204,
                     "text/plain; charset=utf-8",
                     body,
                     origin,
                     extra,
                     method == "HEAD");
            return ready ? 200 : 204;
        }
        if(path == "/v1/album-art")
        {
            bool want_png = false;
            int max_size = 256;
            if(!parse_artwork_query(request->query_string, want_png, max_size))
                return error(400, "invalid_query", origin);

            auto state = m_model->snapshot();
            ArtworkVariant variant;
            if(state.track && state.artwork)
            {
                variant = want_png ? state.artwork->png_variant(max_size) : state.artwork->original();
            }
            std::string extra = "X-OpenLyrics-Instance-Id: " + state.instance_id
                                + "\r\nX-OpenLyrics-Revision: " + std::to_string(state.revision)
                                + "\r\nX-OpenLyrics-Artwork-Revision: " + std::to_string(state.artwork_revision)
                                + "\r\n";
            if(state.track) extra += "X-OpenLyrics-Track-Id: " + state.track_id() + "\r\n";
            state.lyrics.reset();
            state.artwork.reset();

            if(!variant.valid)
            {
                response(connection, 204, "application/octet-stream", "", origin, extra, method == "HEAD");
                return 204;
            }

            const std::string etag = "\"" + variant.hash + "\"";
            extra += "ETag: " + etag + "\r\n";
            if(header(connection, "If-None-Match") == etag)
            {
                response(connection, 304, variant.mime_type, "", origin, extra, true);
                return 304;
            }
            response(connection, 200, variant.mime_type, variant.bytes, origin, extra, method == "HEAD");
            return 200;
        }
        if(const auto asset = m_config.assets.find(std::string(path)); asset != m_config.assets.end())
        {
            response(connection,
                     200,
                     asset->second.mime,
                     asset->second.body,
                     origin,
                     "Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'self'; connect-src "
                     "'self'; base-uri 'none'; frame-ancestors 'none'\r\n",
                     method == "HEAD");
            return 200;
        }
        return error(404, "not_found", origin);
    }
}
