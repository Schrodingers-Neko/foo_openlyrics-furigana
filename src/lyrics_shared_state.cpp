#include "stdafx.h"
#include "lyrics_shared_state.h"
#include "cJSON.h"
#include "hash_utils.h"
#include "mvtf/mvtf.h"
#include "parsers.h"
#include <cmath>
#include <functional>
#include <objidl.h>
#include <wincodec.h>
#include <wrl/client.h>

namespace lyrics_sharing
{
    namespace
    {
        using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
        using Microsoft::WRL::ComPtr;
        constexpr const char* oversized_json =
            R"({"status":"unavailable","reason":"payload_too_large","timed":false,"plain_text":"","lines":[],"kana_metadata":{"present":false,"valid":false}})";

        struct ScopedComInit
        {
            bool should_uninit = false;
            ScopedComInit()
            {
                if(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) should_uninit = true;
            }
            ~ScopedComInit()
            {
                if(should_uninit) CoUninitialize();
            }
        };

        std::string sha256_hex(std::string_view data)
        {
            uint8_t digest[32] = {};
            Sha256Context ctx;
            if(!data.empty()) ctx.add_data(reinterpret_cast<const uint8_t*>(data.data()), data.size());
            ctx.finalise(digest);
            if(ctx.m_error) return {};
            static constexpr char hex[] = "0123456789abcdef";
            std::string out;
            out.reserve(64);
            for(const uint8_t b : digest)
            {
                out.push_back(hex[b >> 4]);
                out.push_back(hex[b & 0x0F]);
            }
            return out;
        }

        std::string sniff_image_mime(std::string_view bytes)
        {
            if(bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xFF
               && static_cast<unsigned char>(bytes[1]) == 0xD8 && static_cast<unsigned char>(bytes[2]) == 0xFF)
                return "image/jpeg";
            if(bytes.size() >= 8 && bytes.substr(0, 8) == "\x89PNG\r\n\x1a\n") return "image/png";
            if(bytes.size() >= 12 && bytes.substr(0, 4) == "RIFF" && bytes.substr(8, 4) == "WEBP")
                return "image/webp";
            if(bytes.size() >= 6 && (bytes.substr(0, 6) == "GIF87a" || bytes.substr(0, 6) == "GIF89a"))
                return "image/gif";
            if(bytes.size() >= 2 && bytes.substr(0, 2) == "BM") return "image/bmp";
            return {};
        }

        bool is_web_image_mime(std::string_view mime)
        {
            return mime == "image/jpeg" || mime == "image/png" || mime == "image/webp" || mime == "image/gif";
        }

        ArtworkVariant encode_bounded_artwork(std::string_view raw_bytes, int max_dim, bool force_png)
        {
            ArtworkVariant result;
            if(raw_bytes.empty() || raw_bytes.size() > 32 * 1024 * 1024) return result;
            const int bounded_dim = std::clamp(max_dim, min_artwork_max_size, default_artwork_max_size);

            ScopedComInit com;
            ComPtr<IWICImagingFactory> factory;
            if(FAILED(CoCreateInstance(CLSID_WICImagingFactory,
                                       nullptr,
                                       CLSCTX_INPROC_SERVER,
                                       IID_IWICImagingFactory,
                                       reinterpret_cast<void**>(factory.GetAddressOf()))))
                return result;

            ComPtr<IWICStream> in_stream;
            if(FAILED(factory->CreateStream(in_stream.GetAddressOf()))) return result;
            if(FAILED(in_stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(raw_bytes.data())),
                                                      static_cast<DWORD>(raw_bytes.size()))))
                return result;

            ComPtr<IWICBitmapDecoder> decoder;
            if(FAILED(factory->CreateDecoderFromStream(in_stream.Get(),
                                                       nullptr,
                                                       WICDecodeMetadataCacheOnLoad,
                                                       decoder.GetAddressOf())))
                return result;

            ComPtr<IWICBitmapFrameDecode> frame;
            if(FAILED(decoder->GetFrame(0, frame.GetAddressOf()))) return result;

            UINT width = 0, height = 0;
            if(FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0 || width > 16384 || height > 16384)
                return result;

            UINT out_w = width, out_h = height;
            if(int(width) > bounded_dim || int(height) > bounded_dim)
            {
                if(width >= height)
                {
                    out_w = UINT(bounded_dim);
                    out_h = std::max(1u, UINT((uint64_t(height) * bounded_dim + width / 2) / width));
                }
                else
                {
                    out_h = UINT(bounded_dim);
                    out_w = std::max(1u, UINT((uint64_t(width) * bounded_dim + height / 2) / height));
                }
            }

            const std::string sniffed_mime = sniff_image_mime(raw_bytes);
            if(!force_png && out_w == width && out_h == height && is_web_image_mime(sniffed_mime)
               && raw_bytes.size() <= max_artwork_bytes)
            {
                result.bytes.assign(raw_bytes);
                result.mime_type = sniffed_mime;
                result.width = int(width);
                result.height = int(height);
                result.hash = sha256_hex(result.bytes);
                result.valid = !result.hash.empty();
                return result;
            }

            ComPtr<IWICBitmapSource> source = frame;
            if(out_w != width || out_h != height)
            {
                ComPtr<IWICBitmapScaler> scaler;
                if(FAILED(factory->CreateBitmapScaler(scaler.GetAddressOf()))) return result;
                if(FAILED(scaler->Initialize(frame.Get(), out_w, out_h, WICBitmapInterpolationModeFant))) return result;
                source = scaler;
            }

            const bool encode_png = force_png || sniffed_mime == "image/png" || sniffed_mime == "image/webp"
                                    || sniffed_mime == "image/gif";
            ComPtr<IStream> out_stream;
            if(FAILED(CreateStreamOnHGlobal(nullptr, TRUE, out_stream.GetAddressOf()))) return result;

            ComPtr<IWICBitmapEncoder> encoder;
            if(FAILED(factory->CreateEncoder(encode_png ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg,
                                             nullptr,
                                             encoder.GetAddressOf())))
                return result;
            if(FAILED(encoder->Initialize(out_stream.Get(), WICBitmapEncoderNoCache))) return result;

            ComPtr<IWICBitmapFrameEncode> enc_frame;
            ComPtr<IPropertyBag2> props;
            if(FAILED(encoder->CreateNewFrame(enc_frame.GetAddressOf(), props.GetAddressOf()))) return result;
            if(!encode_png && props)
            {
                PROPBAG2 option = {};
                option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
                VARIANT val;
                VariantInit(&val);
                val.vt = VT_R4;
                val.fltVal = 0.90f;
                props->Write(1, &option, &val);
            }
            if(FAILED(enc_frame->Initialize(props.Get()))) return result;
            if(FAILED(enc_frame->SetSize(out_w, out_h))) return result;

            WICPixelFormatGUID pf = encode_png ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
            if(FAILED(enc_frame->SetPixelFormat(&pf))) return result;

            ComPtr<IWICBitmapSource> converted;
            if(FAILED(WICConvertBitmapSource(pf, source.Get(), converted.GetAddressOf()))) return result;
            if(FAILED(enc_frame->WriteSource(converted.Get(), nullptr))) return result;
            if(FAILED(enc_frame->Commit()) || FAILED(encoder->Commit())) return result;

            HGLOBAL hglobal = nullptr;
            STATSTG stat = {};
            if(FAILED(GetHGlobalFromStream(out_stream.Get(), &hglobal))
               || FAILED(out_stream->Stat(&stat, STATFLAG_NONAME)))
                return result;
            if(stat.cbSize.QuadPart == 0 || stat.cbSize.QuadPart > max_artwork_bytes) return result;

            const void* locked = GlobalLock(hglobal);
            if(!locked) return result;
            result.bytes.assign(static_cast<const char*>(locked), size_t(stat.cbSize.QuadPart));
            GlobalUnlock(hglobal);

            result.mime_type = encode_png ? "image/png" : "image/jpeg";
            result.width = int(out_w);
            result.height = int(out_h);
            result.hash = sha256_hex(result.bytes);
            result.valid = !result.hash.empty();
            return result;
        }
        size_t quoted_size(const char* text)
        {
            size_t result = 2;
            if(text)
                for(const auto* p = reinterpret_cast<const unsigned char*>(text); *p; ++p)
                    result += *p < 32 ? 6 : (*p == '"' || *p == '\\') ? 2 : 1;
            return result;
        }
        size_t json_size(const cJSON* item)
        {
            if(cJSON_IsString(item)) return quoted_size(item->valuestring);
            if(cJSON_IsNumber(item)) return 32;
            if(!cJSON_IsArray(item) && !cJSON_IsObject(item)) return 5;
            size_t result = 2;
            for(const cJSON* child = item->child; child; child = child->next)
            {
                result += json_size(child) + 1;
                if(cJSON_IsObject(item)) result += quoted_size(child->string) + 1;
                if(result > max_document_bytes) return result;
            }
            return result;
        }
        std::string print_json(const cJSON* item)
        {
            const size_t capacity = json_size(item) + 8;
            if(capacity > max_document_bytes) return {};
            std::vector<char> buffer(capacity);
            if(!cJSON_PrintPreallocated(const_cast<cJSON*>(item), buffer.data(), int(buffer.size()), false)) return {};
            return buffer.data();
        }
        void optional_number(cJSON* parent, const char* name, std::optional<double> value)
        {
            if(value && std::isfinite(*value))
                cJSON_AddNumberToObject(parent, name, *value);
            else
                cJSON_AddNullToObject(parent, name);
        }
        void nullable_string(cJSON* parent, const char* name, const std::string& value)
        {
            if(value.empty())
                cJSON_AddNullToObject(parent, name);
            else
                cJSON_AddStringToObject(parent, name, value.c_str());
        }
    }

    double clock_ms()
    {
        static const auto origin = []
        {
            LARGE_INTEGER value;
            QueryPerformanceCounter(&value);
            return value.QuadPart;
        }();
        static const auto frequency = []
        {
            LARGE_INTEGER value;
            QueryPerformanceFrequency(&value);
            return value.QuadPart;
        }();
        LARGE_INTEGER value;
        QueryPerformanceCounter(&value);
        return double(value.QuadPart - origin) * 1000.0 / double(frequency);
    }

    const ArtworkVariant& Artwork::original() const
    {
        std::call_once(m_original_once,
                       [this] { m_original = encode_bounded_artwork(raw_bytes, default_artwork_max_size, false); });
        return m_original;
    }

    ArtworkVariant Artwork::png_variant(int max_size) const
    {
        const int clamped = std::clamp(max_size, min_artwork_max_size, default_artwork_max_size);
        {
            std::lock_guard lock(m_png_mutex);
            if(const auto it = m_png_cache.find(clamped); it != m_png_cache.end()) return it->second;
        }
        auto encoded = encode_bounded_artwork(raw_bytes, clamped, true);
        std::lock_guard lock(m_png_mutex);
        auto [it, inserted] = m_png_cache.emplace(clamped, std::move(encoded));
        return it->second;
    }

    const EncodedDocument& Document::encoded() const
    {
        std::call_once(
            m_encoded_once,
            [this]
            {
                Json root(cJSON_CreateObject(), cJSON_Delete);
                cJSON_AddStringToObject(root.get(), "status", status.c_str());
                nullable_string(root.get(), "reason", reason);
                cJSON_AddBoolToObject(root.get(), "timed", data && data->IsTimestamped());
                cJSON* kana = cJSON_AddObjectToObject(root.get(), "kana_metadata");
                cJSON_AddBoolToObject(kana, "present", data && data->has_kana_metadata);
                cJSON_AddBoolToObject(kana, "valid", data && data->kana_metadata_valid);
                cJSON* lines = cJSON_AddArrayToObject(root.get(), "lines");
                std::string plain;
                if(data)
                {
                    // Avoid constructing an unbounded JSON tree for pathological input.
                    size_t units = 0;
                    for(const auto& line : data->lines)
                    {
                        units += line.text.size() + 64;
                        for(const auto& span : line.furigana)
                            units += span.reading.size() + 64;
                        if(units > max_document_bytes) break;
                    }
                    if(units > max_document_bytes) m_encoded.oversized = true;
                    if(!m_encoded.oversized)
                        for(size_t i = 0; i < data->lines.size(); ++i)
                        {
                            const auto& line = data->lines[i];
                            const std::string text = from_tstring(line.text);
                            if(i) plain += '\n';
                            plain += text;
                            cJSON* output = cJSON_CreateObject();
                            cJSON_AddItemToArray(lines, output);
                            cJSON_AddStringToObject(output, "text", text.c_str());
                            optional_number(output,
                                            "time_seconds",
                                            line.timestamp == DBL_MAX ? std::nullopt
                                                                      : std::optional(data->LineTimestamp(i)));
                            cJSON* spans = cJSON_AddArrayToObject(output, "furigana");
                            if(data->kana_metadata_valid)
                                for(const auto& span : line.furigana)
                                {
                                    cJSON* reading = cJSON_CreateObject();
                                    cJSON_AddItemToArray(spans, reading);
                                    cJSON_AddNumberToObject(reading, "start", double(span.start));
                                    cJSON_AddNumberToObject(reading, "length", double(span.length));
                                    cJSON_AddStringToObject(reading, "reading", from_tstring(span.reading).c_str());
                                }
                        }
                    if(!m_encoded.oversized) m_encoded.lrc = from_tstring(parsers::lrc::expand_text(*data, false));
                }
                cJSON_AddStringToObject(root.get(), "plain_text", plain.c_str());
                if(!m_encoded.oversized) m_encoded.json = print_json(root.get());
                if(m_encoded.json.empty() || m_encoded.lrc.size() > max_document_bytes) m_encoded.oversized = true;
                if(m_encoded.oversized)
                {
                    m_encoded.lrc.clear();
                    m_encoded.json = oversized_json;
                }
            });
        return m_encoded;
    }

    std::string Snapshot::track_id() const
    {
        return track ? instance_id + ":" + std::to_string(epoch) : std::string();
    }
    bool Snapshot::should_acquire_for_display() const
    {
        if(!track || !lyrics || lyrics->status == "ready" || lyrics->status == "waiting_metadata"
           || lyrics->reason == "missing_file")
            return false;
        // Supersede an active local-only search only when display demand changes source eligibility.
        // Terminal states request a normal search, which still applies the existing avoidance policies.
        return lyrics->status != "searching" || lyrics->reason == "no_display_demand";
    }
    std::string Snapshot::json(bool playback_only, double serialized_at_ms) const
    {
        Json root(cJSON_CreateObject(), cJSON_Delete);
        cJSON_AddNumberToObject(root.get(), "api_version", 1);
        cJSON_AddStringToObject(root.get(), "instance_id", instance_id.c_str());
        cJSON_AddNumberToObject(root.get(), "sequence", double(sequence));
        cJSON_AddNumberToObject(root.get(), "revision", double(revision));
        nullable_string(root.get(), "track_id", track_id());
        cJSON_AddNumberToObject(root.get(), "server_time_ms", serialized_at_ms);
        cJSON* timing = cJSON_AddObjectToObject(root.get(), "playback");
        cJSON_AddStringToObject(timing, "state", playback.state.c_str());
        optional_number(timing, "position_seconds", playback.position_seconds);
        cJSON_AddNumberToObject(timing, "sampled_at_ms", playback.sampled_at_ms);
        if(!playback_only)
        {
            if(track)
            {
                cJSON* metadata = cJSON_AddObjectToObject(root.get(), "track");
                cJSON_AddStringToObject(metadata, "artist", track->artist.c_str());
                cJSON_AddStringToObject(metadata, "title", track->title.c_str());
                cJSON_AddStringToObject(metadata, "album", track->album.c_str());
                optional_number(metadata, "duration_seconds", track->duration_seconds);
                const auto& encoded = lyrics->encoded();
                cJSON_AddItemToObject(root.get(), "lyrics", cJSON_Parse(encoded.json.c_str()));

                cJSON* art = cJSON_AddObjectToObject(root.get(), "artwork");
                const ArtworkVariant info = artwork ? artwork->original() : ArtworkVariant {};
                cJSON_AddBoolToObject(art, "available", info.valid);
                cJSON_AddNumberToObject(art, "revision", double(artwork_revision));
                if(info.valid)
                {
                    cJSON_AddStringToObject(art, "mime_type", info.mime_type.c_str());
                    cJSON_AddNumberToObject(art, "width", double(info.width));
                    cJSON_AddNumberToObject(art, "height", double(info.height));
                    cJSON_AddNumberToObject(art, "byte_length", double(info.bytes.size()));
                    cJSON_AddStringToObject(art, "hash", info.hash.c_str());
                }
                else
                {
                    cJSON_AddNullToObject(art, "mime_type");
                    cJSON_AddNullToObject(art, "width");
                    cJSON_AddNullToObject(art, "height");
                    cJSON_AddNumberToObject(art, "byte_length", 0);
                    cJSON_AddNullToObject(art, "hash");
                }
            }
            else
            {
                cJSON_AddNullToObject(root.get(), "track");
                cJSON_AddNullToObject(root.get(), "lyrics");
                cJSON_AddNullToObject(root.get(), "artwork");
            }
            cJSON* display = cJSON_AddObjectToObject(root.get(), "display");
            cJSON_AddBoolToObject(display, "furigana_enabled", furigana_enabled);
        }
        std::string result = print_json(root.get());
        if(result.empty() && !playback_only)
        {
            // Keep the v1 envelope valid even when metadata plus lyrics exceed the limit.
            cJSON_ReplaceItemInObject(root.get(), "lyrics", cJSON_Parse(oversized_json));
            cJSON* metadata = cJSON_GetObjectItem(root.get(), "track");
            for(const char* field : { "artist", "title", "album" })
            {
                const auto* value = cJSON_GetObjectItem(metadata, field);
                if(cJSON_IsString(value) && quoted_size(value->valuestring) > 16384)
                    cJSON_ReplaceItemInObject(metadata, field, cJSON_CreateString(""));
            }
            result = print_json(root.get());
        }
        return result;
    }

    Model::Model(std::string instance_id)
    {
        m_state.instance_id = std::move(instance_id);
        document("unavailable");
    }
    void Model::document(std::string status, std::string reason, std::shared_ptr<const LyricData> data)
    {
        auto next = std::make_shared<Document>();
        next->status = std::move(status);
        next->reason = std::move(reason);
        next->data = std::move(data);
        m_state.lyrics = std::move(next);
    }
    void Model::changed(bool content)
    {
        ++m_state.sequence;
        if(content) ++m_state.revision;
        m_changed.notify_all();
    }
    Snapshot Model::snapshot() const
    {
        std::lock_guard lock(m_mutex);
        return m_state;
    }
    Snapshot Model::wait(uint64_t sequence, std::chrono::milliseconds timeout) const
    {
        std::unique_lock lock(m_mutex);
        if(m_state.sequence == sequence) m_changed.wait_for(lock, timeout);
        return m_state;
    }
    void Model::wake() const
    {
        m_changed.notify_all();
    }
    void Model::begin_track(Track track,
                            bool paused,
                            double position,
                            double baseline,
                            bool waiting,
                            double now,
                            bool preserve_artwork)
    {
        std::lock_guard lock(m_mutex);
        ++m_state.epoch;
        ++m_acquisition;
        ++m_content;
        m_state.track = std::move(track);
        if(!preserve_artwork)
        {
            m_state.artwork.reset();
            ++m_state.artwork_revision;
        }
        m_state.radio_baseline = baseline;
        m_state.playback = { paused ? "paused" : "playing", std::max(0.0, position - baseline), now };
        document(waiting ? "waiting_metadata" : "unavailable");
        changed(true);
    }
    void Model::stop(double now)
    {
        std::lock_guard lock(m_mutex);
        ++m_state.epoch;
        ++m_acquisition;
        ++m_content;
        m_state.track.reset();
        m_state.artwork.reset();
        ++m_state.artwork_revision;
        m_state.radio_baseline = 0;
        m_state.playback = { "stopped", {}, now };
        document("unavailable");
        changed(true);
    }
    void Model::update_metadata(Track track, bool lyrics_identity_changed)
    {
        std::lock_guard lock(m_mutex);
        if(!m_state.track || *m_state.track == track) return;
        m_state.track = std::move(track);
        if(lyrics_identity_changed)
        {
            ++m_content;
            ++m_acquisition;
            document("unavailable", "metadata_changed");
        }
        changed(true);
    }
    void Model::sample(std::string state, double raw_position, double now)
    {
        std::lock_guard lock(m_mutex);
        m_state.playback = { std::move(state),
                             m_state.track ? std::optional(std::max(0.0, raw_position - m_state.radio_baseline))
                                           : std::nullopt,
                             now };
        changed(false);
    }
    SearchToken Model::search_started(std::string restriction)
    {
        std::lock_guard lock(m_mutex);
        ++m_acquisition;
        document("searching", std::move(restriction));
        changed(true);
        return { m_state.epoch, m_acquisition, m_content };
    }
    bool Model::accepts_locked(SearchToken token) const
    {
        return m_state.track && token == SearchToken { m_state.epoch, m_acquisition, m_content };
    }
    bool Model::accepts(SearchToken token) const
    {
        std::lock_guard lock(m_mutex);
        return accepts_locked(token);
    }
    bool Model::search_finished(SearchToken token, std::string restriction)
    {
        std::lock_guard lock(m_mutex);
        if(!accepts_locked(token)) return false;
        const std::string status = restriction.empty() ? "not_found" : "skipped";
        document(status, std::move(restriction));
        changed(true);
        return true;
    }
    bool Model::publish(std::shared_ptr<const LyricData> data, std::optional<SearchToken> token)
    {
        std::lock_guard lock(m_mutex);
        if(!m_state.track || (token && !accepts_locked(*token))) return false;
        ++m_content;
        ++m_acquisition;
        document("ready", {}, std::move(data));
        changed(true);
        return true;
    }
    void Model::clear(std::string reason)
    {
        std::lock_guard lock(m_mutex);
        const std::string status = reason == "instrumental" ? "skipped" : "unavailable";
        ++m_content;
        ++m_acquisition;
        document(status, std::move(reason));
        changed(true);
    }
    void Model::set_furigana(bool visible)
    {
        std::lock_guard lock(m_mutex);
        if(m_state.furigana_enabled != visible)
        {
            m_state.furigana_enabled = visible;
            changed(true);
        }
    }
    bool Model::set_artwork(std::string bytes)
    {
        std::lock_guard lock(m_mutex);
        if(!m_state.track) return false;
        if(bytes.empty())
        {
            if(!m_state.artwork) return false;
            m_state.artwork.reset();
            ++m_state.artwork_revision;
            changed(true);
            return true;
        }
        if(m_state.artwork && m_state.artwork->raw_bytes == bytes) return false;
        auto next = std::make_shared<Artwork>();
        next->raw_bytes = std::move(bytes);
        next->revision = ++m_state.artwork_revision;
        m_state.artwork = std::move(next);
        changed(true);
        return true;
    }

#if MVTF_TESTS_ENABLED
    MVTF_TEST(sharing_first_display_retries_terminal_states_without_duplicate_acquisition)
    {
        Model model("test");
        ASSERT(!model.snapshot().should_acquire_for_display());
        model.begin_track({}, false, 0, 0, true, 0);
        ASSERT(!model.snapshot().should_acquire_for_display());
        model.begin_track({}, false, 0, 0, false, 1);
        ASSERT(model.snapshot().should_acquire_for_display());
        auto token = model.search_started("");
        ASSERT(!model.snapshot().should_acquire_for_display());
        model.search_finished(token, "");
        ASSERT(model.snapshot().should_acquire_for_display());
        token = model.search_started("no_display_demand");
        ASSERT(model.snapshot().should_acquire_for_display());
        token = model.search_started("instrumental");
        ASSERT(!model.snapshot().should_acquire_for_display());
        model.search_finished(token, "instrumental");
        ASSERT(model.snapshot().should_acquire_for_display());
        model.clear("missing_file");
        ASSERT(!model.snapshot().should_acquire_for_display());
        model.publish(std::make_shared<LyricData>(parsers::lrc::parse({}, "ready")));
        ASSERT(!model.snapshot().should_acquire_for_display());
    }
    MVTF_TEST(sharing_dispatcher_discards_old_service_and_out_of_order_demand)
    {
        auto gate = std::make_shared<SubscriptionGate>();
        const auto generation = gate->reconfigure();
        size_t clients = 0;
        std::vector<std::function<void()>> posted;
        const auto post = [&](uint64_t service, uint64_t version, size_t count)
        {
            posted.push_back(
                [&, service, version, count]
                {
                    if(gate->accept(service, version)) clients = count;
                });
        };
        post(generation, 2, 0);
        post(generation, 1, 1);
        for(const auto& callback : posted)
            callback();
        ASSERT(clients == 0);
        posted.clear();
        post(generation, 3, 1);
        const auto replacement = gate->reconfigure();
        post(replacement, 1, 2);
        for(const auto& callback : posted)
            callback();
        ASSERT(clients == 2);
        gate->alive = false;
        ASSERT(!gate->accept(replacement, 2));
    }
    MVTF_TEST(sharing_demand_grace_and_multiple_clients)
    {
        DisplayDemand demand;
        ASSERT(!demand.present(0));
        ASSERT(demand.set(1, 1));
        ASSERT(!demand.set(2, 2));
        ASSERT(!demand.set(0, 10));
        ASSERT(demand.present(15009));
        ASSERT(!demand.present(15010));
        ASSERT(demand.set(1, 15011));
        demand.set(0, 16000);
        ASSERT(!demand.set(1, 16001));
        demand.set(0, 16002, true);
        ASSERT(!demand.present(16002));
    }
    MVTF_TEST(sharing_state_rejects_old_tracks_searches_and_edits)
    {
        Model model("test");
        model.begin_track({ "A", "one", "", {} }, false, 0, 0, false, 1);
        const auto old = model.search_started("");
        model.begin_track({ "B", "two", "", {} }, false, 0, 0, false, 2);
        model.begin_track({ "A", "one", "", {} }, false, 0, 0, false, 3);
        ASSERT(!model.accepts(old));
        const auto newer = model.search_started("");
        auto data = std::make_shared<LyricData>(parsers::lrc::parse({}, "[00:01.00]new"));
        ASSERT(model.publish(data));
        ASSERT(!model.publish(data, newer));
        ASSERT(!model.search_finished(newer, ""));
        model.clear("deleted");
        ASSERT(model.snapshot().lyrics->reason == "deleted");
        model.stop(5);
        ASSERT(!model.snapshot().track && model.snapshot().playback.state == "stopped");
    }
    MVTF_TEST(sharing_serializes_offset_unicode_kana_and_radio_time)
    {
        Model model("test");
        model.begin_track({ "artist", "title", "album", {} }, false, 105, 100, false, 10);
        auto data = std::make_shared<LyricData>(
            parsers::lrc::parse({}, "[offset:2000]\n[00:01.00]😀日\n[00:03.00]\nuntimed\n[kana:1ひ]"));
        ASSERT(model.publish(data));
        model.set_furigana(false);
        const auto snapshot = model.snapshot();
        ASSERT(snapshot.playback.position_seconds == 5);
        Json json(cJSON_Parse(snapshot.json().c_str()), cJSON_Delete);
        ASSERT(json != nullptr);
        const cJSON* lyrics = cJSON_GetObjectItem(json.get(), "lyrics");
        const cJSON* first = cJSON_GetArrayItem(cJSON_GetObjectItem(lyrics, "lines"), 0);
        ASSERT(cJSON_GetObjectItem(first, "time_seconds")->valuedouble == -1);
        const cJSON* span = cJSON_GetArrayItem(cJSON_GetObjectItem(first, "furigana"), 0);
        ASSERT(span && cJSON_GetObjectItem(span, "start")->valuedouble == 2);
        ASSERT(snapshot.lyrics->encoded().lrc.find("[kana:1ひ]") != std::string::npos);
        const auto revision = snapshot.revision;
        model.sample("paused", 110, 20);
        ASSERT(model.snapshot().revision == revision && model.snapshot().playback.position_seconds == 10);
    }
    MVTF_TEST(sharing_terminal_states_and_size_limits)
    {
        Model model("test");
        model.begin_track({}, true, 0, 0, false, 0);
        auto token = model.search_started("no_display_demand");
        ASSERT(model.search_finished(token, "no_display_demand"));
        ASSERT(model.snapshot().lyrics->status == "skipped");
        token = model.search_started("");
        ASSERT(model.search_finished(token, ""));
        ASSERT(model.snapshot().lyrics->status == "not_found");
        auto huge = std::make_shared<LyricData>();
        huge->lines.push_back({ std::tstring(max_document_bytes, _T('a')), DBL_MAX });
        ASSERT(model.publish(huge));
        ASSERT(model.snapshot().lyrics->encoded().oversized);
        ASSERT(model.snapshot().lyrics->encoded().lrc.empty());
        const auto serialized = model.snapshot().json(false, 10);
        ASSERT(serialized.size() < 1024);
        ASSERT(serialized.find("payload_too_large") != std::string::npos);
        ASSERT(serialized.find("\"api_version\":1") != std::string::npos);
    }
    MVTF_TEST(sharing_serializes_mixed_blocks_and_invalid_kana_without_spans)
    {
        Model model("test");
        model.begin_track({}, false, 0, 0, false, 10);
        auto data = std::make_shared<LyricData>();
        data->timestamp_offset = 2;
        data->has_kana_metadata = true;
        data->kana_metadata_valid = true;
        data->lines = { { _T("😀𠮷日\nmultiline"), 1, { { 2, 2, _T("よし") } } },
                        { _T(""), 3 },
                        { _T("untimed"), DBL_MAX } };
        model.publish(data);
        Json output(cJSON_Parse(model.snapshot().json(false, 20).c_str()), cJSON_Delete);
        ASSERT(cJSON_GetObjectItem(output.get(), "server_time_ms")->valuedouble == 20);
        const auto* lyrics = cJSON_GetObjectItem(output.get(), "lyrics");
        ASSERT(std::string(cJSON_GetObjectItem(lyrics, "plain_text")->valuestring) == "😀𠮷日\nmultiline\n\nuntimed");
        const auto* lines = cJSON_GetObjectItem(lyrics, "lines");
        const auto* first = cJSON_GetArrayItem(lines, 0);
        const auto* span = cJSON_GetArrayItem(cJSON_GetObjectItem(first, "furigana"), 0);
        ASSERT(cJSON_GetObjectItem(span, "length")->valuedouble == 2);
        ASSERT(cJSON_GetObjectItem(first, "time_seconds")->valuedouble == -1);
        ASSERT(cJSON_IsNull(cJSON_GetObjectItem(cJSON_GetArrayItem(lines, 2), "time_seconds")));
        auto invalid = std::make_shared<LyricData>(*data);
        invalid->kana_metadata_valid = false;
        model.publish(invalid);
        output.reset(cJSON_Parse(model.snapshot().json(false, 30).c_str()));
        lyrics = cJSON_GetObjectItem(output.get(), "lyrics");
        first = cJSON_GetArrayItem(cJSON_GetObjectItem(lyrics, "lines"), 0);
        ASSERT(cJSON_GetArraySize(cJSON_GetObjectItem(first, "furigana")) == 0);
    }
    MVTF_TEST(sharing_metadata_changes_and_radio_epochs_invalidate_acquisition)
    {
        Model model("test");
        model.begin_track({ "artist", "first", "album", {} }, false, 50, 50, false, 1);
        const auto old = model.search_started("");
        const auto epoch = model.snapshot().epoch;
        model.begin_track({ "artist", "second", "album", {} }, true, 75, 75, false, 2);
        ASSERT(model.snapshot().epoch != epoch && !model.accepts(old));
        ASSERT(model.snapshot().playback.position_seconds == 0);
        model.sample("paused", 79, 3);
        ASSERT(model.snapshot().playback.position_seconds == 4);
        const auto search = model.search_started("");
        model.update_metadata({ "changed artist", "second", "album", {} }, true);
        ASSERT(!model.accepts(search));
        ASSERT(model.snapshot().lyrics->reason == "metadata_changed");
        const auto ready = std::make_shared<LyricData>(parsers::lrc::parse({}, "plain"));
        model.publish(ready);
        model.update_metadata({ "changed artist", "second", "album", 100 }, false);
        ASSERT(model.snapshot().lyrics->data == ready);
        const auto late = model.search_started("");
        model.clear("instrumental");
        ASSERT(model.snapshot().lyrics->status == "skipped");
        ASSERT(!model.publish(ready, late));
    }
#endif
}
