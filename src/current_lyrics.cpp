#include "stdafx.h"
#include "current_lyrics.h"
#include "lyric_metadata.h"
#include "lyric_search.h"
#include "tag_util.h"
#include "ui_hooks.h"

namespace current_lyrics
{
    namespace
    {
        metadb_handle_ptr playing_track;
        metadb_v2_rec_t playing_info;
        lyrics_sharing::DisplayDemand demand;
        lyrics_sharing::Track metadata(const metadb_v2_rec_t& info)
        {
            lyrics_sharing::Track result;
            result.artist = track_metadata(info, "artist");
            result.album = track_metadata(info, "album");
            result.title = track_metadata(info, "title");
            if(info.info.is_valid() && info.info->info().get_length() > 0)
                result.duration_seconds = info.info->info().get_length();
            return result;
        }
        bool same_metadata(const metadb_v2_rec_t& a, const metadb_v2_rec_t& b)
        {
            for(const char* field : { "artist", "album", "title" })
                if(track_metadata(a, field) != track_metadata(b, field)) return false;
            return true;
        }
        bool matches(metadb_handle_ptr track, const metadb_v2_rec_t& info, uint64_t epoch)
        {
            return playing_track.is_valid() && track == playing_track && same_metadata(info, playing_info)
                   && (!track_is_remote(track) || epoch == model()->snapshot().epoch);
        }
    }
    std::shared_ptr<lyrics_sharing::Model> model()
    {
        static const auto value = []
        {
            GUID guid = {};
            CoCreateGuid(&guid);
            wchar_t text[40] = {};
            StringFromGUID2(guid, text, 40);
            return std::make_shared<lyrics_sharing::Model>(from_tstring(std::tstring_view(text)));
        }();
        return value;
    }
    void begin_track(metadb_handle_ptr track, metadb_v2_rec_t info, bool waiting_metadata, double baseline)
    {
        core_api::ensure_main_thread();
        const bool same_track = playing_track.is_valid() && playing_track == track;
        playing_track = track;
        playing_info = info;
        const auto playback = playback_control::get();
        model()->begin_track(metadata(info),
                             playback->is_paused(),
                             playback->playback_get_position(),
                             baseline,
                             waiting_metadata,
                             lyrics_sharing::clock_ms(),
                             same_track);
        apply_current_lyrics_to_panels();
    }
    bool metadata_edited(metadb_handle_ptr target)
    {
        core_api::ensure_main_thread();
        if(playing_track.is_empty() || target != playing_track || track_is_remote(target)) return false;
        const auto info = get_full_metadata(target);
        const bool changed = !same_metadata(info, playing_info);
        playing_info = info;
        model()->update_metadata(metadata(info), changed);
        if(changed) apply_current_lyrics_to_panels();
        return changed;
    }
    void stop()
    {
        core_api::ensure_main_thread();
        playing_track.release();
        playing_info = {};
        model()->stop(lyrics_sharing::clock_ms());
        apply_current_lyrics_to_panels();
    }
    void sample_playback()
    {
        core_api::ensure_main_thread();
        const auto playback = playback_control::get();
        const double before = lyrics_sharing::clock_ms();
        const double position = playback->playback_get_position();
        const double after = lyrics_sharing::clock_ms();
        model()->sample(playing_track.is_empty() ? "stopped"
                        : playback->is_paused()  ? "paused"
                                                 : "playing",
                        position,
                        (before + after) / 2);
        model()->set_furigana(preferences::furigana::enabled());
    }
    void publish(LyricUpdate update)
    {
        core_api::ensure_main_thread();
        if(update.type == LyricUpdate::Type::AutoSearch
           && (!update.search_token || !model()->accepts(*update.search_token)
               || !matches(update.track, update.track_info, update.search_token->epoch)))
            return;
        const auto target = update.track;
        const auto info = update.track_info;
        const auto token = update.search_token;
        const auto epoch = update.target_epoch;
        auto result = io::process_available_lyric_update(std::move(update));
        if(!result) return;
        lyric_metadata_log_retrieved(info, *result);
        if(matches(target, info, token ? token->epoch : epoch)
           && model()->publish(std::make_shared<LyricData>(std::move(*result)), token))
        {
            if(token) clear_search_avoidance(info);
            apply_current_lyrics_to_panels();
        }
    }
    void accept_processed(LyricData data, metadb_handle_ptr track, const metadb_v2_rec_t& info, uint64_t epoch)
    {
        core_api::ensure_main_thread();
        if(matches(track, info, epoch) && model()->publish(std::make_shared<LyricData>(std::move(data))))
            apply_current_lyrics_to_panels();
    }
    void clear(metadb_handle_ptr track, const metadb_v2_rec_t& info, std::string reason, std::optional<uint64_t> epoch)
    {
        core_api::ensure_main_thread();
        if(matches(track, info, epoch.value_or(capture_epoch(track, info))))
        {
            model()->clear(std::move(reason));
            apply_current_lyrics_to_panels();
        }
    }
    uint64_t capture_epoch(metadb_handle_ptr track, const metadb_v2_rec_t& info)
    {
        core_api::ensure_main_thread();
        return playing_track.is_valid() && playing_track == track && same_metadata(info, playing_info)
                   ? model()->snapshot().epoch
                   : 0;
    }
    metadb_handle_ptr track()
    {
        core_api::ensure_main_thread();
        return playing_track;
    }
    metadb_v2_rec_t track_info()
    {
        core_api::ensure_main_thread();
        return playing_info;
    }
    bool external_display_present()
    {
        core_api::ensure_main_thread();
        return demand.present(lyrics_sharing::clock_ms());
    }
    void set_external_clients(size_t clients, bool force_remove)
    {
        core_api::ensure_main_thread();
        if(demand.set(clients, lyrics_sharing::clock_ms(), force_remove)) acquire_lyrics_for_external_display();
    }
    const char* restriction_reason(SearchAvoidanceReason reason)
    {
        switch(reason)
        {
            case SearchAvoidanceReason::Allowed: return "";
            case SearchAvoidanceReason::NoVisiblePanels: return "no_display_demand";
            case SearchAvoidanceReason::MarkedInstrumental: return "instrumental";
            case SearchAvoidanceReason::MatchesSkipFilter: return "skip_filter";
            case SearchAvoidanceReason::RepeatedFailures: return "repeated_failures";
            default: return "";
        }
    }
    void search_finished(lyrics_sharing::SearchToken token, SearchAvoidanceReason restriction)
    {
        core_api::ensure_main_thread();
        if(model()->search_finished(token, restriction_reason(restriction)))
        {
            if(restriction == SearchAvoidanceReason::Allowed) search_avoidance_log_search_failure(playing_info);
            apply_current_lyrics_to_panels();
        }
    }
    void set_artwork(const void* data, size_t size)
    {
        core_api::ensure_main_thread();
        if(data && size > 0)
            model()->set_artwork(std::string(static_cast<const char*>(data), size));
        else
            model()->set_artwork({});
    }
}
