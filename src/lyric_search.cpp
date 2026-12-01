#include "stdafx.h"

#pragma warning(push, 0)
#include <foobar2000/SDK/metadb_info_container_impl.h>
#pragma warning(pop)

#include "logging.h"
#include "lyric_io.h"
#include "lyric_search.h"
#include "metadb_index_search_avoidance.h"
#include "metrics.h"
#include "tag_util.h"
#include "ui_hooks.h"
#include "current_lyrics.h"
#include <atomic>

struct SearchTracker
{
    std::unique_ptr<LyricSearchHandle> handle;
    SearchAvoidanceReason avoidance_reason;
    lyrics_sharing::SearchToken token;
};

class LyricAutosearchManager : public initquit, private play_callback
{
public:
    void on_init() override;
    void on_quit() override;

private:
    void on_playback_starting(play_control::t_track_command /*cmd*/, bool /*paused*/) override {}
    void on_playback_new_track(metadb_handle_ptr track) override;
    void on_playback_stop(play_control::t_stop_reason reason) override;
    void on_playback_seek(double /*time*/) override { current_lyrics::sample_playback(); }
    void on_playback_pause(bool /*state*/) override { current_lyrics::sample_playback(); }
    void on_playback_edited(metadb_handle_ptr track) override
    {
        if(current_lyrics::metadata_edited(track)) initiate_search(track, current_lyrics::track_info(), false);
    }
    void on_playback_dynamic_info(const file_info& /*info*/) override {}
    void on_playback_dynamic_info_track(const file_info& info) override;
    void on_playback_time(double /*time*/) override {}
    void on_volume_change(float /*new_volume*/) override {}

    void initiate_search(metadb_handle_ptr track, metadb_v2_rec_t track_info, bool ignore_search_avoidance);
    void check_for_available_updates();
    std::optional<std::string> get_progress_message();
    void handle_album_art(album_art_data::ptr art_data);

    std::vector<SearchTracker> m_search_handles;
    std::mutex m_handle_mutex;

    friend void initiate_lyrics_autosearch(metadb_handle_ptr, metadb_v2_rec_t, bool);
    friend std::optional<std::string> get_autosearch_progress_message();
    friend void acquire_lyrics_for_external_display();
    std::atomic<bool> m_alive = false;
    std::atomic<bool> m_tick_pending = false;
    now_playing_album_art_notify* m_albumart_listen_handle = nullptr;
};
namespace
{
    static initquit_factory_t<LyricAutosearchManager> g_lyric_autosearch_manager;
}

// =========================================
// Free functions that expose the public API
// =========================================
void initiate_lyrics_autosearch(metadb_handle_ptr track, metadb_v2_rec_t track_info, bool ignore_search_avoidance)
{
    core_api::ensure_main_thread(); // Required by `initiate_search`
    g_lyric_autosearch_manager.get_static_instance().initiate_search(track, track_info, ignore_search_avoidance);
}
std::optional<std::string> get_autosearch_progress_message()
{
    core_api::ensure_main_thread();
    return g_lyric_autosearch_manager.get_static_instance().get_progress_message();
}
void acquire_lyrics_for_external_display()
{
    core_api::ensure_main_thread();
    const auto state = current_lyrics::model()->snapshot();
    const auto track = current_lyrics::track();
    if(track.is_empty() || !state.should_acquire_for_display()) return;
    g_lyric_autosearch_manager.get_static_instance().initiate_search(track, current_lyrics::track_info(), false);
}

// ==============================================
// Instance functions that handle the actual work
// ==============================================
void LyricAutosearchManager::on_init()
{
    m_alive = true;
    current_lyrics::model()->set_furigana(preferences::furigana::enabled());
    play_callback_manager::get()->register_callback(this,
                                                    flag_on_playback_new_track | flag_on_playback_stop
                                                        | flag_on_playback_dynamic_info_track | flag_on_playback_seek
                                                        | flag_on_playback_pause | flag_on_playback_edited,
                                                    true);

    now_playing_album_art_notify_manager::ptr art_manager = now_playing_album_art_notify_manager::get();
    m_albumart_listen_handle = art_manager->add([this](album_art_data::ptr art_data) { handle_album_art(art_data); });
    if(album_art_data::ptr current_art = art_manager->current(); current_art != nullptr)
    {
        handle_album_art(current_art);
    }

    fb2k::splitTask(
        [this]()
        {
            double last_tick = 0;
            while(!fb2k::mainAborter().is_aborting())
            {
                check_for_available_updates();
                const double now = lyrics_sharing::clock_ms();
                if(now - last_tick >= 1000 && !m_tick_pending.exchange(true))
                {
                    last_tick = now;
                    fb2k::inMainThread([this]
                    {
                        m_tick_pending = false;
                        if(m_alive) current_lyrics::sample_playback();
                    });
                }
                Sleep(50);
            }
        });
}

void LyricAutosearchManager::on_quit()
{
    m_alive = false;
    if(m_albumart_listen_handle != nullptr)
    {
        now_playing_album_art_notify_manager::get()->remove(m_albumart_listen_handle);
        m_albumart_listen_handle = nullptr;
    }
    play_callback_manager::get()->unregister_callback(this);
    current_lyrics::stop();
}

void LyricAutosearchManager::handle_album_art(album_art_data::ptr art_data)
{
    if(!m_alive || art_data == nullptr) return;
    if(core_api::is_main_thread())
    {
        current_lyrics::set_artwork(art_data->data(), art_data->size());
        return;
    }
    fb2k::inMainThread(
        [this, art_data]
        {
            if(m_alive && art_data != nullptr) current_lyrics::set_artwork(art_data->data(), art_data->size());
        });
}

void LyricAutosearchManager::check_for_available_updates()
{
    const auto is_search_complete = [this](const SearchTracker& tracker)
    {
        const std::unique_ptr<LyricSearchHandle>& handle = tracker.handle;

        const bool is_complete = handle->is_complete();
        const bool has_result = handle->has_result(); // Check after completion so a final result cannot be missed.
        const bool didnt_find_anything = (!has_result && is_complete);
        if(has_result)
        {
            LyricUpdate update = { handle->get_result(),
                                   handle->get_track(),
                                   handle->get_track_info(),
                                   handle->get_type(), tracker.token };
            announce_lyric_update(std::move(update));
        }

        if(didnt_find_anything)
        {
            fb2k::inMainThread([this, token = tracker.token, reason = tracker.avoidance_reason]
            {
                if(m_alive) current_lyrics::search_finished(token, reason);
            });
        }
        return is_complete;
    };

    m_handle_mutex.lock();
    auto new_end = std::remove_if(m_search_handles.begin(), m_search_handles.end(), is_search_complete);
    m_search_handles.erase(new_end, m_search_handles.end());
    m_handle_mutex.unlock();
}

void LyricAutosearchManager::initiate_search(metadb_handle_ptr track,
                                             metadb_v2_rec_t track_info,
                                             bool ignore_search_avoidance)
{
    core_api::ensure_main_thread(); // Required by `search_avoidance_allows_search`

    const SearchAvoidanceReason avoid_reason = ignore_search_avoidance
                                                   ? SearchAvoidanceReason::Allowed
                                                   : search_avoidance_allows_search(track, track_info);
    const bool search_local_only = (avoid_reason != SearchAvoidanceReason::Allowed);
    const auto token = current_lyrics::model()->search_started(current_lyrics::restriction_reason(avoid_reason));
    apply_current_lyrics_to_panels();
    // NOTE: We also track a generation counter that increments every time you change the search config
    //       so that if you don't find lyrics with some active sources and then add more, it'll search
    //       again at least once, possibly finding something if there are new active sources.
    if(search_local_only)
    {
        LOG_INFO("Search avoidance skipped remote sources for this track: %s",
                 search_avoid_reason_to_string(avoid_reason));
    }

    auto handle = std::make_unique<LyricSearchHandle>(LyricUpdate::Type::AutoSearch,
                                                      track,
                                                      track_info,
                                                      fb2k::mainAborter());
    io::search_for_lyrics(*handle, search_local_only);

    m_handle_mutex.lock();
    m_search_handles.push_back({ std::move(handle), avoid_reason, token });
    m_handle_mutex.unlock();

    if(IsIconic(core_api::get_main_window()) || (avoid_reason == SearchAvoidanceReason::NoVisiblePanels))
    {
        metrics::log_hidden_search();
    }
}

std::optional<std::string> LyricAutosearchManager::get_progress_message()
{
    core_api::ensure_main_thread();

    metadb_handle_ptr now_playing = nullptr;
    service_ptr_t<playback_control> playback = playback_control::get();
    const bool has_now_playing = playback->get_now_playing(now_playing);

    if(has_now_playing)
    {
        std::lock_guard lock(m_handle_mutex);
        for(const SearchTracker& tracker : m_search_handles)
        {
            assert(tracker.handle != nullptr);
            if((tracker.handle->get_type() == LyricUpdate::Type::AutoSearch)
               && (tracker.handle->get_track() == now_playing))
            {
                if(current_lyrics::model()->accepts(tracker.token)) return tracker.handle->get_progress();
            }
        }
    }

    return {};
}

void LyricAutosearchManager::on_playback_new_track(metadb_handle_ptr track)
{
    assert(track != nullptr);
    core_api::ensure_main_thread(); // Required by `initiate_search`

    const bool search_postponed_for_dynamic_info = track_is_remote(
        track); // If this is an internet radio then don't search until we get dynamic track info
    const bool search_skipped_for_missing_local_file = !search_postponed_for_dynamic_info && !track_exists_on_filesystem(
        track); // Skip search for missing local files as it can create lyric files and directories for missing paths
    const auto info = get_full_metadata(track);
    current_lyrics::begin_track(track, info, search_postponed_for_dynamic_info);
    if(search_skipped_for_missing_local_file)
    {
        current_lyrics::clear(track, info, "missing_file");
    }
    const bool should_search = !search_postponed_for_dynamic_info && !search_skipped_for_missing_local_file;
    if(!should_search)
    {
        LOG_INFO("Skipping new-playback search. %s, %s",
                 search_postponed_for_dynamic_info ? "the search is being postponed waiting for dynamic info"
                                                   : "we're not waiting for dynamic track info",
                 search_skipped_for_missing_local_file ? "the search is being skipped due to a missing local file"
                                                       : "the search is not being skipped due to a missing local file");
        return;
    }

    initiate_search(track, info, false);
}

void LyricAutosearchManager::on_playback_dynamic_info_track(const file_info& info)
{
    core_api::ensure_main_thread(); // Required by `initiate_search`

    service_ptr_t<playback_control> playback = playback_control::get();
    metadb_handle_ptr track;
    if(!playback->get_now_playing(track))
    {
        return;
    }

    // NOTE: This is not called when we start playing tracks that are not remote/internet radio
    service_ptr_t<metadb_info_container_const_impl> info_container_impl =
        new service_impl_t<metadb_info_container_const_impl>();
    info_container_impl->m_info = info;

    metadb_v2_rec_t meta_record = {};
    meta_record.info = info_container_impl;

    const bool same_remote_track = (current_lyrics::track() == track);
    current_lyrics::begin_track(track, std::move(meta_record), false, playback->playback_get_position());
    if(same_remote_track)
    {
        if(album_art_data::ptr current_art = now_playing_album_art_notify_manager::get()->current();
           current_art != nullptr)
        {
            handle_album_art(current_art);
        }
    }
    initiate_search(track, current_lyrics::track_info(), false);
}

void LyricAutosearchManager::on_playback_stop(play_control::t_stop_reason reason)
{
    if(reason != play_control::t_stop_reason::stop_reason_starting_another)
    {
        current_lyrics::stop();
    }
}
