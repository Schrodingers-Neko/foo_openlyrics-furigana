#pragma once

#include "stdafx.h"

#include "furigana_service.h"
#include "img_processing.h"
#include "lyric_io.h"
#include "metadb_index_search_avoidance.h"
#include "ruby_layout.h"

class LyricPanel : public CWindowImpl<LyricPanel>, protected ui_config_callback_impl, private play_callback
{
public:
    // ATL window class declaration. Replace class name with your own when reusing code.
    DECLARE_WND_CLASS_EX(TEXT("{32CB89E1-3EA5-4AE7-A6E6-2DEA68A04D53}"), CS_VREDRAW | CS_HREDRAW | CS_DBLCLKS, (-1))

    LyricPanel();

    void on_playback_starting(play_control::t_track_command /*cmd*/, bool /*paused*/) override {}
    void on_playback_new_track(metadb_handle_ptr track) override;
    void on_playback_stop(play_control::t_stop_reason reason) override;
    void on_playback_seek(double time) override;
    void on_playback_pause(bool state) override;
    void on_playback_edited(metadb_handle_ptr track) override;
    void on_playback_dynamic_info(const file_info& /*info*/) override {}
    void on_playback_dynamic_info_track(const file_info& info) override;
    void on_playback_time(double /*time*/) override {}
    void on_volume_change(float /*new_volume*/) override {}

    CRect compute_background_image_rect();
    void load_custom_background_image();
    virtual void compute_background_image(); // TODO: Only virtual to support the external window
    void on_album_art_retrieved(album_art_data::ptr art_data);

    BEGIN_MSG_MAP_EX(LyricPanel)
    MSG_WM_CREATE(OnWindowCreate)
    MSG_WM_DESTROY(OnWindowDestroy)

    MSG_WM_NCCALCSIZE(OnNonClientCalcSize)
    MSG_WM_NCHITTEST(OnNonClientHitTest)
    MSG_WM_NCMOUSEMOVE(OnNonClientMouseMove)
    MSG_WM_NCMOUSELEAVE(OnNonClientMouseLeave)
    MSG_WM_MOUSELEAVE(OnMouseLeave)

    MSG_WM_MOVE(OnWindowMove)
    MSG_WM_SIZE(OnWindowResize)
    MSG_WM_TIMER(OnTimer)
    MSG_WM_ERASEBKGND(OnEraseBkgnd)
    MSG_WM_PAINT(OnPaint)
    MSG_WM_CONTEXTMENU(OnContextMenu)
    MSG_WM_LBUTTONDBLCLK(OnDoubleClick)
    MSG_WM_MOUSEWHEEL(OnMouseWheel)
    MSG_WM_MOUSEMOVE(OnMouseMove)
    MSG_WM_LBUTTONDOWN(OnLMBDown)
    MSG_WM_LBUTTONUP(OnLMBUp)
    END_MSG_MAP()

protected:
    virtual bool is_panel_ui_in_edit_mode() = 0;

    // Window events overridden by the external window
    virtual LRESULT OnWindowCreate(LPCREATESTRUCT);
    virtual void OnWindowDestroy();
    virtual void OnWindowMove(CPoint /*new_origin*/) {}
    virtual void OnWindowResize(UINT request_type, CSize new_size);
    virtual UINT OnNonClientHitTest(CPoint point);
    virtual LRESULT OnNonClientCalcSize(BOOL calc_valid_rects, LPARAM lparam);
    virtual void OnNonClientMouseMove(UINT /*virtual_keys*/, CPoint /*point*/) {}
    virtual void OnNonClientMouseLeave() {}
    virtual void OnMouseLeave() {}
    virtual void OnMouseMove(UINT virtualKeys, CPoint point);
    virtual void OnLMBDown(UINT virtualKeys, CPoint point);
    virtual void OnLMBUp(UINT virtualKeys, CPoint point);

    void ui_colors_changed() override;

private:
    LRESULT OnTimer(WPARAM);
    virtual void OnPaint(CDCHandle); // TODO: Only virtual to support the external window
    BOOL OnEraseBkgnd(CDCHandle);
    void OnContextMenu(CWindow window, CPoint point);
    void OnDoubleClick(UINT virtualKeys, CPoint cursorPos);
    LRESULT OnMouseWheel(UINT virtualKeys, short rotation, CPoint point);

    void StartTimer();

protected: // TODO: Only protected to support the external window
    void StopTimer();

private:
    void DrawNoLyrics(HDC dc, CRect client_area);
    void DrawUntimedLyrics(HDC dc, CRect client_area);
    void DrawTimestampedLyrics(HDC dc, CRect client_area);
    int LyricLineHeight(HDC dc, CRect rect, const LyricDataLine& line);
    int DrawLyricLine(HDC dc, CRect rect, const LyricDataLine& line, CPoint origin);
    int LyricRubyBand(HDC dc, CRect rect, const LyricDataLine& line);
    const std::optional<RubyLayout>& GetRubyLayout(HDC dc, CRect rect, const LyricDataLine& line);
    RubyLayoutCache m_gdi_ruby_cache;
    CFont m_gdi_ruby_font;
    LOGFONT m_gdi_ruby_font_spec = {};

protected: // TODO: Only protected to support the external window
    struct PlaybackTimeInfo
    {
        double current_time;
        double track_length;
    };
    PlaybackTimeInfo get_playback_time();
    int clamp_manual_scroll(int minimum, int maximum);

private:
    bool m_timerRunning = false;
    UINT_PTR m_panel_update_timer;

protected: // TODO: These two are only protected to support the external window
    LyricData m_lyrics;
    const LyricData& display_lyrics() const;
    bool reserve_generated_band() const
    {
        return m_generation_reserve_band;
    }
    void set_source_lyrics(LyricData lyrics);
    void request_generated_furigana();
    virtual void clear_ruby_layouts();
    metadb_handle_ptr m_now_playing; // TODO: metadb_handle_v2 when we move to requiring fb2k v2.0
    metadb_v2_rec_t m_now_playing_info;

private:
    void apply_shared_lyrics(const lyrics_sharing::Snapshot& state);
    std::optional<LyricData> m_generated_display;
    std::shared_ptr<void> m_generation_ticket;
    uint64_t m_generation_panel_id = 0;
    bool m_force_japanese = false;
    bool m_generation_reserve_band = false;

    SearchAvoidanceReason m_auto_search_avoided_reason = SearchAvoidanceReason::Allowed;
    uint64_t m_auto_search_avoided_timestamp = 0;

    HDC m_back_buffer;
    HBITMAP m_back_buffer_bitmap;

    std::optional<CPoint> m_manual_scroll_start;
    int m_manual_scroll_distance = 0;

    now_playing_album_art_notify* m_albumart_listen_handle = nullptr;
    Image m_albumart_original = {};
    Image m_custom_img_original = {};

protected: // TODO: Only protected to support the external window
    Image m_background_img = {};
    // TODO: We should consolidate the panel implementations:
    // Once we have metrics showing people actually use the external window,
    // we can update the regular implementation to use D2D as well and then
    // most of the above protected members could be made private.

    friend void apply_current_lyrics_to_panels();
    friend void refresh_generated_furigana();
    friend void announce_generated_furigana(uint64_t,
                                            const std::shared_ptr<void>&,
                                            furigana_generation::GeneratedAnnotations);
};
