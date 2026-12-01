#pragma once

#include "lyric_data.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>

namespace lyrics_sharing
{
    constexpr size_t max_document_bytes = 8 * 1024 * 1024;
    constexpr size_t max_artwork_bytes = 2 * 1024 * 1024;
    constexpr int default_artwork_max_size = 512;
    constexpr int min_artwork_max_size = 64;
    double clock_ms();

    // Accepted on the host main thread; administrative/network threads only read the atomics.
    struct SubscriptionGate
    {
        std::atomic<bool> alive = true;
        std::atomic<uint64_t> generation = 0;
        uint64_t clients_version = 0;
        uint64_t reconfigure()
        {
            clients_version = 0;
            return ++generation;
        }
        bool accept(uint64_t service_generation, uint64_t version)
        {
            if(!alive || generation != service_generation || version <= clients_version) return false;
            clients_version = version;
            return true;
        }
    };

    class DisplayDemand
    {
    public:
        bool present(double now) const
        {
            return m_clients > 0 || now < m_until;
        }
        bool set(size_t clients, double now, bool force_remove = false)
        {
            const bool was_present = present(now);
            if(force_remove)
            {
                m_clients = 0;
                m_until = 0;
                return false;
            }
            if(m_clients && !clients) m_until = now + 15000;
            m_clients = clients;
            return clients > 0 && !was_present;
        }

    private:
        size_t m_clients = 0;
        double m_until = 0;
    };

    struct SearchToken
    {
        uint64_t epoch = 0;
        uint64_t acquisition = 0;
        uint64_t content = 0;
        bool operator==(const SearchToken&) const = default;
    };
    struct Track
    {
        std::string artist, title, album;
        std::optional<double> duration_seconds;
        bool operator==(const Track&) const = default;
    };
    struct Playback
    {
        std::string state = "stopped";
        std::optional<double> position_seconds;
        double sampled_at_ms = 0;
    };
    struct EncodedDocument
    {
        std::string json;
        std::string lrc;
        bool oversized = false;
    };
    struct ArtworkVariant
    {
        std::string bytes;
        std::string mime_type;
        int width = 0;
        int height = 0;
        std::string hash;
        bool valid = false;
    };
    struct Artwork
    {
        std::string raw_bytes;
        uint64_t revision = 0;
        const ArtworkVariant& original() const;
        ArtworkVariant png_variant(int max_size) const;

    private:
        mutable std::once_flag m_original_once;
        mutable ArtworkVariant m_original;
        mutable std::mutex m_png_mutex;
        mutable std::map<int, ArtworkVariant> m_png_cache;
    };
    struct Document
    {
        std::string status = "unavailable", reason;
        std::shared_ptr<const LyricData> data;
        const EncodedDocument& encoded() const;

    private:
        mutable std::once_flag m_encoded_once;
        mutable EncodedDocument m_encoded;
    };
    struct Snapshot
    {
        std::string instance_id;
        uint64_t sequence = 0, revision = 0, epoch = 0, artwork_revision = 0;
        std::optional<Track> track;
        Playback playback;
        double radio_baseline = 0;
        bool furigana_enabled = true;
        std::shared_ptr<const Document> lyrics;
        std::shared_ptr<const Artwork> artwork;
        std::string track_id() const;
        bool should_acquire_for_display() const;
        std::string json(bool playback_only = false, double serialized_at_ms = clock_ms()) const;
    };

    // No SDK calls or handles. Production mutates on the main thread; workers only read/wait.
    class Model
    {
    public:
        explicit Model(std::string instance_id);
        Snapshot snapshot() const;
        Snapshot wait(uint64_t sequence, std::chrono::milliseconds timeout) const;
        void wake() const;
        void begin_track(Track track,
                         bool paused,
                         double raw_position,
                         double baseline,
                         bool waiting_metadata,
                         double now,
                         bool preserve_artwork = false);
        void stop(double now);
        void update_metadata(Track track, bool lyrics_identity_changed);
        void sample(std::string state, double raw_position, double now);
        SearchToken search_started(std::string restriction);
        bool accepts(SearchToken token) const;
        bool search_finished(SearchToken token, std::string restriction);
        bool publish(std::shared_ptr<const LyricData> lyrics, std::optional<SearchToken> token = {});
        void clear(std::string reason);
        void set_furigana(bool visible);
        bool set_artwork(std::string bytes);

    private:
        bool accepts_locked(SearchToken token) const;
        void changed(bool content);
        void document(std::string status, std::string reason = {}, std::shared_ptr<const LyricData> data = {});
        mutable std::mutex m_mutex;
        mutable std::condition_variable m_changed;
        Snapshot m_state;
        uint64_t m_acquisition = 0, m_content = 0;
    };
}
