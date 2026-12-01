#pragma once
#include "lyric_io.h"
#include "lyrics_shared_state.h"
#include "metadb_index_search_avoidance.h"

namespace current_lyrics
{
    std::shared_ptr<lyrics_sharing::Model> model();
    // Host operations below are main-thread-only.
    void begin_track(metadb_handle_ptr track, metadb_v2_rec_t info, bool waiting_metadata, double baseline = 0);
    void stop();
    bool metadata_edited(metadb_handle_ptr track);
    void sample_playback();
    void publish(LyricUpdate update);
    void accept_processed(LyricData data, metadb_handle_ptr track, const metadb_v2_rec_t& info, uint64_t epoch);
    void clear(metadb_handle_ptr track,
               const metadb_v2_rec_t& info,
               std::string reason,
               std::optional<uint64_t> epoch = {});
    void set_artwork(const void* data, size_t size);
    uint64_t capture_epoch(metadb_handle_ptr track, const metadb_v2_rec_t& info);
    metadb_handle_ptr track();
    metadb_v2_rec_t track_info();
    bool external_display_present();
    void set_external_clients(size_t clients, bool force_remove = false);
    const char* restriction_reason(SearchAvoidanceReason reason);
    void search_finished(lyrics_sharing::SearchToken token, SearchAvoidanceReason restriction);
}
