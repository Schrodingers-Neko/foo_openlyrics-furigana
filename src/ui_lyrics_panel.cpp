#include "stdafx.h"

#pragma warning(push, 0)
#include <foobar2000/SDK/metadb_info_container_impl.h>
#include <foobar2000/helpers/BumpableElem.h>
#include <libPPUI/win32_op.h>
#pragma warning(pop)

#include "img_processing.h"
#include "logging.h"
#include "lyric_auto_edit.h"
#include "lyric_data.h"
#include "lyric_io.h"
#include "lyric_metadata.h"
#include "lyric_search.h"
#include "math_util.h"
#include "metadb_index_search_avoidance.h"
#include "metrics.h"
#include "mvtf/mvtf.h"
#include "preferences.h"
#include "sources/lyric_source.h"
#include "tag_util.h"
#include "timer_block.h"
#include "ui_hooks.h"
#include "ui_lyrics_panel.h"
#include "current_lyrics.h"
#include "ui_util.h"
#include "win32_util.h"

namespace
{
    // NOTE: This needs to be stored per-instance so that they all have their own
    //       timers, and stopping/starting doesn't fail when they conflict
    //       (e.g by having several panels all try to stop the same timer).
    static UINT_PTR PANEL_UPDATE_TIMER = 2304692;

    static std::vector<LyricPanel*> g_active_panels;
    static uint64_t next_generation_panel_id = 1;
}

LyricPanel::LyricPanel()
    : m_panel_update_timer(PANEL_UPDATE_TIMER)
    , m_now_playing(nullptr)
    , m_lyrics()
{
    PANEL_UPDATE_TIMER++;
    m_generation_panel_id = next_generation_panel_id++;
}

const LyricData& LyricPanel::display_lyrics() const
{
    return m_generated_display ? *m_generated_display : m_lyrics;
}

void LyricPanel::clear_ruby_layouts()
{
    m_gdi_ruby_cache.clear();
}

void LyricPanel::set_source_lyrics(LyricData lyrics)
{
    m_lyrics = std::move(lyrics);
    request_generated_furigana();
}

void announce_generated_furigana(uint64_t panel_id,
                                 const std::shared_ptr<void>& ticket,
                                 furigana_generation::GeneratedAnnotations annotations)
{
    if(!furigana_generation::active()) return;
    for(auto* panel : g_active_panels)
    {
        if(panel->m_generation_panel_id != panel_id || panel->m_generation_ticket != ticket
           || annotations.size() != panel->m_lyrics.lines.size())
            continue;
        panel->m_generated_display = panel->m_lyrics;
        for(size_t i = 0; i < annotations.size(); ++i)
            panel->m_generated_display->lines[i].furigana = std::move(annotations[i]);
        panel->clear_ruby_layouts();
        panel->Invalidate();
    }
}

void LyricPanel::request_generated_furigana()
{
    m_generation_ticket.reset();
    m_generated_display.reset();
    clear_ruby_layouts();
    if(!furigana_generation::active()) m_force_japanese = false;
    const auto service = furigana_generation::service();
    m_generation_reserve_band = service && furigana_generation::active()
                                && service->status().dictionary == furigana_generation::DictionaryState::Ready
                                && furigana_generation::eligible(m_lyrics, m_force_japanese);
    if(m_generation_reserve_band)
    {
        m_generation_ticket = std::make_shared<int>(0);
        std::weak_ptr<void> weak = m_generation_ticket;
        const uint64_t id = m_generation_panel_id;
        service->request(
            m_lyrics,
            m_force_japanese,
            [id, weak](auto result)
            {
                if(const auto ticket = weak.lock()) announce_generated_furigana(id, ticket, std::move(result));
            },
            [weak] { return weak.expired(); });
    }
    if(m_hWnd) Invalidate();
}

void refresh_generated_furigana()
{
    core_api::ensure_main_thread();
    current_lyrics::model()->set_furigana(preferences::furigana::enabled());
    for(auto* panel : g_active_panels)
        panel->request_generated_furigana();
}

void LyricPanel::on_album_art_retrieved(album_art_data::ptr art_data)
{
    if(art_data == nullptr)
    {
        return;
    }
    if(preferences::background::image_type() != BackgroundImageType::AlbumArt)
    {
        return;
    }

    TIME_FUNCTION();
    LOG_INFO("New album art data retrieved");

    std::optional<Image> maybe_img = decode_image((const uint8_t*)art_data->data(), art_data->size());
    if(!maybe_img.has_value())
    {
        LOG_WARN("Failed to load album art image");
        return;
    }
    m_albumart_original = std::move(maybe_img.value());
    compute_background_image();
}

CRect LyricPanel::compute_background_image_rect()
{
    CRect client_rect;
    WIN32_OP_D(GetClientRect(&client_rect))

    CSize size = {};
    size.cx = client_rect.Width();
    size.cy = client_rect.Height();

    if(preferences::background::maintain_img_aspect_ratio())
    {
        const double img_aspect_ratio = double(m_albumart_original.width) / double(m_albumart_original.height);
        const int width_when_scaling_to_fit_y = int(double(client_rect.Height()) * img_aspect_ratio);
        const int height_when_scaling_to_fit_x = int(double(client_rect.Width()) / img_aspect_ratio);

        if(width_when_scaling_to_fit_y > client_rect.Width())
        {
            size.cx = client_rect.Width();
            size.cy = height_when_scaling_to_fit_x;
        }
        else if(height_when_scaling_to_fit_x > client_rect.Height())
        {
            size.cx = width_when_scaling_to_fit_y;
            size.cy = client_rect.Height();
        }
    }

    // Centre the image in the available space
    CPoint topleft = {};
    topleft.x = (client_rect.Width() - size.cx) / 2;
    topleft.y = (client_rect.Height() - size.cy) / 2;

    CRect result = {};
    result.left = topleft.x;
    result.top = topleft.y;
    result.right = topleft.x + size.cx;
    result.bottom = topleft.y + size.cy;
    return result;
}

void LyricPanel::load_custom_background_image()
{
    const std::string path = preferences::background::custom_image_path();
    LOG_INFO("Load custom background image from: %s", path.c_str());

    std::optional<Image> maybe_img = load_image(path.c_str());
    if(maybe_img.has_value())
    {
        assert(maybe_img.value().valid());
        LOG_INFO("Loaded custom %dx%d background image", maybe_img.value().width, maybe_img.value().height);
        m_custom_img_original = std::move(maybe_img.value());
    }
    else
    {
        LOG_WARN("Failed to load custom background image from path: %s", path.c_str());
        m_custom_img_original = {};
    }
}

void LyricPanel::compute_background_image()
{
    TIME_FUNCTION();

    CRect client_rect;
    WIN32_OP_D(GetClientRect(&client_rect))
    if((client_rect.Width() == 0) || (client_rect.Height() == 0))
    {
        // This happens, for example, when we minimize the external window.
        // In that case there's no point re-computing the (now empty) background.
        // If we keep the original image around then it'll still be here when we
        // maximise again.
        LOG_INFO("Ignoring request to compute zero-size background image");
        return;
    }

    Image bg_colour = {};
    switch(preferences::background::fill_type())
    {
        case BackgroundFillType::Default:
        {
            const RGBAColour colour = from_colorref(defaultui::background_colour());
            bg_colour = generate_background_colour(client_rect.Width(), client_rect.Height(), colour);
        }
        break;

        case BackgroundFillType::SolidColour:
        {
            const RGBAColour colour = from_colorref(preferences::background::colour());
            bg_colour = generate_background_colour(client_rect.Width(), client_rect.Height(), colour);
        }
        break;

        case BackgroundFillType::Gradient:
        {
            RGBAColour topleft = from_colorref(preferences::background::gradient_tl());
            RGBAColour topright = from_colorref(preferences::background::gradient_tr());
            RGBAColour botleft = from_colorref(preferences::background::gradient_bl());
            RGBAColour botright = from_colorref(preferences::background::gradient_br());

            bg_colour = generate_background_colour(client_rect.Width(),
                                                   client_rect.Height(),
                                                   topleft,
                                                   topright,
                                                   botleft,
                                                   botright);
        }
        break;
    }

    const BackgroundImageType img_type = preferences::background::image_type();
    if(img_type == BackgroundImageType::None)
    {
        m_background_img = std::move(bg_colour);
    }
    else
    {
        const CRect img_rect = compute_background_image_rect();
        const double bg_opacity = preferences::background::image_opacity();
        const int blur_radius = preferences::background::blur_radius();

        Image resized_img = {};
        if(img_type == BackgroundImageType::AlbumArt)
        {
            resized_img = resize_image(m_albumart_original, img_rect.Width(), img_rect.Height());
        }
        else if(img_type == BackgroundImageType::CustomImage)
        {
            resized_img = resize_image(m_custom_img_original, img_rect.Width(), img_rect.Height());
        }
        else
        {
            LOG_WARN("Unrecognised background image type: %d", int(img_type));
            assert(false);
        }

        // The resized image will be invalid if there was no album art or no custom image.
        if(resized_img.valid())
        {
            const Image combined_img = lerp_offset_image(bg_colour, resized_img, img_rect.TopLeft(), bg_opacity);
            m_background_img = blur_image(combined_img, blur_radius);
        }
        else
        {
            m_background_img = std::move(bg_colour);
        }
    }

    toggle_image_rgba_bgra_inplace(m_background_img);
}

void LyricPanel::on_playback_new_track(metadb_handle_ptr track)
{
    const bool track_changed = (track != m_now_playing);
    m_now_playing = track;
    m_now_playing_info = get_full_metadata(track);
    m_manual_scroll_distance = 0;

    // NOTE: If playback is paused on startup then this gets called with the paused track,
    //       but playback is paused so we don't actually want to run the timer
    service_ptr_t<playback_control> playback = playback_control::get();
    if(!playback->is_paused())
    {
        StartTimer();
    }

    if(track_changed && (preferences::background::image_type() == BackgroundImageType::AlbumArt))
    {
        m_background_img = {};
        m_albumart_original = {};
    }

    if(track_changed)
    {
        m_force_japanese = false;
        // Current source lyrics are replaced by the component-wide model.
    }
}

void LyricPanel::on_playback_dynamic_info_track(const file_info& info)
{
    // NOTE: This is not called when we start playing tracks that are not remote/internet radio
    service_ptr_t<metadb_info_container_const_impl> info_container_impl =
        new service_impl_t<metadb_info_container_const_impl>();
    info_container_impl->m_info = info;

    metadb_v2_rec_t meta_record = {};
    meta_record.info = info_container_impl;

    m_now_playing_info = meta_record;
    m_manual_scroll_distance = 0;
    m_force_japanese = false;
    // The shared model clears source lyrics on radio track transitions.
}

void LyricPanel::on_playback_stop(play_control::t_stop_reason reason)
{
    // When starting another track, track-change calculations will all be
    // handled when the new track starts (immediately after this callback).
    if(reason == play_control::t_stop_reason::stop_reason_starting_another)
    {
        return;
    }

    m_now_playing = nullptr;
    m_now_playing_info = {};
    m_force_japanese = false;
    // The shared model clears source lyrics on stop.
    m_auto_search_avoided_reason = SearchAvoidanceReason::Allowed;
    StopTimer();

    m_albumart_original = {};
    compute_background_image();
    Invalidate(); // Draw one more time to clear the panel
}

void LyricPanel::on_playback_pause(bool state)
{
    if(state)
    {
        StopTimer();
    }
    else
    {
        StartTimer();
    }
}

void LyricPanel::on_playback_seek(double /*time*/)
{
    Invalidate(); // Draw again to update the scroll for the new seek time
}
void LyricPanel::on_playback_edited(metadb_handle_ptr track)
{
    if(track == m_now_playing && !track_is_remote(track)) m_now_playing_info = get_full_metadata(track);
}

void LyricPanel::ui_colors_changed()
{
    // This callback executes when the fb2k UI colour config is changed (including toggling dark mode).
    // We depend on the UI colour config in some cases for background creation, so re-run that when
    // the config changes for consistency.
    compute_background_image();
}

LRESULT LyricPanel::OnWindowCreate(LPCREATESTRUCT /*params*/)
{
    service_ptr_t<playback_control> playback = playback_control::get();
    metadb_handle_ptr track;
    if(playback->get_now_playing(track))
    {
        on_playback_new_track(track);
    }

    g_active_panels.push_back(this);
    const auto current = current_lyrics::model()->snapshot();
    if(track.is_valid() && track == current_lyrics::track()) m_now_playing_info = current_lyrics::track_info();
    apply_shared_lyrics(current);

    // Register for notifications about available album art
    now_playing_album_art_notify_manager::ptr art_manager = now_playing_album_art_notify_manager::get();
    m_albumart_listen_handle = art_manager->add([this](album_art_data::ptr art_data)
                                                { return on_album_art_retrieved(art_data); });

    // If there's already a track playing that we have art for, then immediately process
    // that art, because we're not going to get a callback for it (that's already happened!)
    album_art_data::ptr current_art = art_manager->current();
    if(current_art != nullptr)
    {
        on_album_art_retrieved(current_art);
    }

    if(preferences::background::image_type() == BackgroundImageType::CustomImage)
    {
        load_custom_background_image();
        // We don't need to compute the composited background image here, because this
        // callback is going to be followed shortly by WM_SIZE, where we'll recompute
        // anyway.
    }

    const uint32_t playback_flags = flag_on_playback_new_track | flag_on_playback_stop | flag_on_playback_seek
                                    | flag_on_playback_pause | flag_on_playback_dynamic_info_track | flag_on_playback_edited;
    play_callback_manager::get()->register_callback(this, playback_flags, false);
    return 0;
}

void LyricPanel::OnWindowDestroy()
{
    m_generation_ticket.reset();
    play_callback_manager::get()->unregister_callback(this);

    if(m_back_buffer_bitmap != nullptr) DeleteObject(m_back_buffer_bitmap);
    if(m_back_buffer != nullptr) DeleteDC(m_back_buffer);

    // Prevent us from getting album-art callbacks after destruction
    now_playing_album_art_notify_manager::ptr art_manager = now_playing_album_art_notify_manager::get();
    art_manager->remove(m_albumart_listen_handle);

    auto panel_iter = std::find(g_active_panels.begin(), g_active_panels.end(), this);
    assert(panel_iter != g_active_panels.end());
    if(panel_iter != g_active_panels.end())
    {
        g_active_panels.erase(panel_iter);
    }
}

void LyricPanel::OnWindowResize(UINT /*request_type*/, CSize new_size)
{
    if(m_back_buffer != nullptr) DeleteDC(m_back_buffer);
    if(m_back_buffer_bitmap != nullptr) DeleteObject(m_back_buffer_bitmap);

    CRect client_rect;
    WIN32_OP_D(GetClientRect(&client_rect))

    HDC front_buffer = GetDC();
    m_back_buffer = CreateCompatibleDC(front_buffer);
    m_back_buffer_bitmap = CreateCompatibleBitmap(front_buffer, new_size.cx, new_size.cy);
    SelectObject(m_back_buffer, m_back_buffer_bitmap);
    ReleaseDC(front_buffer);

    SetBkMode(m_back_buffer, TRANSPARENT);
    if(!m_background_img.valid() || (client_rect.Width() != m_background_img.width)
       || (client_rect.Height() != m_background_img.height))
    {
        compute_background_image();
    }
}

LRESULT LyricPanel::OnNonClientCalcSize(BOOL /*calc_valid_rects*/, LPARAM /*lparam*/)
{
    SetMsgHandled(false);
    return 0;
}

UINT LyricPanel::OnNonClientHitTest(CPoint /*point*/)
{
    SetMsgHandled(false);
    return 0;
}

LRESULT LyricPanel::OnTimer(WPARAM /*wParam*/)
{
    Invalidate();
    return 0;
}

BOOL LyricPanel::OnEraseBkgnd(CDCHandle /*dc*/)
{
    // NOTE: It isn't strictly required to implement this behaviour, but it's an optimisation.
    //       By default (if we return FALSE here or don't overload this at all), the window
    //       will be erased (filled with the background colour) when invalidated (to prepare
    //       for drawing). However we draw the correct background during our paint anyway
    //       so there is no need for the system (or us) to do it again here.
    return TRUE;
}

static int _WrapSimpleLyricsLineToRect(HDC dc, CRect clip_rect, std::tstring_view line, const CPoint* origin)
{
    TEXTMETRIC font_metrics = {};
    WIN32_OP_D(GetTextMetrics(dc, &font_metrics))
    const int line_height = font_metrics.tmHeight + preferences::display::linegap();

    if(line.length() == 0)
    {
        return line_height;
    }

    int visible_width = clip_rect.Width();

    // This serves as an upper bound on the number of chars we draw on a single line.
    // Used to prevent GDI from having to compute the size of very long strings.
    int generous_max_chars = 256;
    if(font_metrics.tmAveCharWidth > 0)
    {
        assert(visible_width >= 0);
        const int avg_chars_that_fit = (visible_width / font_metrics.tmAveCharWidth) + 1;
        generous_max_chars = 3 * avg_chars_that_fit;
    }

    assert(line.length() <= INT_MAX);
    std::tstring_view text_outstanding = line;
    int total_height = 0;
    while(text_outstanding.length() > 0)
    {
        size_t leading_spaces = find_first_nonwhitespace(text_outstanding);
        text_outstanding.remove_prefix(std::min(leading_spaces, text_outstanding.size()));

        size_t last_not_space = find_last_nonwhitespace(text_outstanding);
        if(last_not_space != std::tstring_view::npos)
        {
            size_t trailing_spaces = text_outstanding.length() - 1 - last_not_space;
            text_outstanding.remove_suffix(trailing_spaces);
        }

        size_t next_line_start_index = text_outstanding.length();
        int chars_to_draw = std::min(int(text_outstanding.length()), generous_max_chars);
        while(true)
        {
            SIZE line_size;
            BOOL extent_success = GetTextExtentPoint32(dc, text_outstanding.data(), chars_to_draw, &line_size);
            if(!extent_success)
            {
                LOG_WARN("Failed to compute lyric line extents");
                return 0;
            }

            if((chars_to_draw == 0) || (line_size.cx <= visible_width))
            {
                break;
            }
            else
            {
                assert(chars_to_draw > 0);
                const int previous_space_index = int(find_last_whitespace(text_outstanding, chars_to_draw - 1));
                if(previous_space_index == std::tstring::npos)
                {
                    // There is a single word that doesn't fit on the line
                    // This should be rare so just draw it rather than trying to split words.
                    break;
                }
                else
                {
                    next_line_start_index = previous_space_index;
                    chars_to_draw = previous_space_index;
                }
            }
        }

        bool draw_requested = (origin != nullptr);
        if(draw_requested)
        {
            int draw_y = origin->y + total_height;
            bool clipped = (draw_y + font_metrics.tmDescent < clip_rect.top)
                           || (draw_y - font_metrics.tmAscent > clip_rect.bottom);
            if(!clipped)
            {
                BOOL draw_success = TextOut(dc, origin->x, draw_y, text_outstanding.data(), chars_to_draw);
                if(!draw_success)
                {
                    LOG_WARN("Failed to draw lyrics text: %d", GetLastError());
                    return 0;
                }
            }
        }

        total_height += line_height;
        text_outstanding = text_outstanding.substr(next_line_start_index);
    }

    return total_height;
}

// Ordinarily a single "line" from the lyric data is just one row (pre-wrapping) of text.
// However if multiple lines have the exact same timestamp, they get combined and are presented
// here as a single "line" that contains newline chars.
// We refer to these here as simple & compound lines.
static int _WrapCompoundLyricsLineToRect(HDC dc, CRect clip_rect, std::tstring_view line, CPoint* origin)
{
    if(line.length() == 0)
    {
        return _WrapSimpleLyricsLineToRect(dc, clip_rect, line, origin);
    }

    int result = 0;
    size_t start_index = 0;
    while(start_index < line.length())
    {
        size_t end_index = std::min(line.length(), line.find('\n', start_index));
        size_t length = end_index - start_index;
        std::tstring_view view(&line.data()[start_index], length);
        int row_height = _WrapSimpleLyricsLineToRect(dc, clip_rect, view, origin);
        if(origin != nullptr)
        {
            origin->y += row_height;
        }
        result += row_height;
        start_index = end_index + 1;
    }
    return result;
}

static int ComputeWrappedLyricLineHeight(HDC dc, CRect clip_rect, const std::tstring& line)
{
    return _WrapCompoundLyricsLineToRect(dc, clip_rect, line, nullptr);
}

static int DrawWrappedLyricLine(HDC dc, CRect clip_rect, const std::tstring_view line, CPoint origin)
{
    return _WrapCompoundLyricsLineToRect(dc, clip_rect, line, &origin);
}

static const std::optional<RubyLayout>& get_gdi_ruby_layout(HDC dc,
                                                            const LyricDataLine& line,
                                                            const RubyLayoutSettings& settings,
                                                            RubyLayoutCache& cache,
                                                            CFont& ruby_font,
                                                            LOGFONT& font_spec)
{
    LOGFONT ruby_font_spec = settings.font;
    ruby_font_spec.lfHeight = ruby_font_spec.lfHeight < 0 ? -std::max(1L, -ruby_font_spec.lfHeight / 2)
                                                          : std::max(1L, ruby_font_spec.lfHeight / 2);
    ruby_font_spec.lfWidth = 0;
    if(ruby_font.IsNull() || memcmp(&ruby_font_spec, &font_spec, sizeof(ruby_font_spec)) != 0)
    {
        if(!ruby_font.IsNull()) ruby_font.DeleteObject();
        ruby_font.CreateFontIndirect(&ruby_font_spec);
        font_spec = ruby_font_spec;
    }
    return cache.get(line,
                     settings,
                     [&](std::tstring_view text, bool ruby) -> std::optional<RubyTextMetrics>
                     {
                         if(ruby && ruby_font.IsNull()) return {};
                         HGDIOBJ previous = ruby ? SelectObject(dc, ruby_font) : nullptr;
                         SIZE size = {};
                         TEXTMETRIC metrics = {};
                         const bool success = GetTextExtentPoint32(dc, text.data(), int(text.size()), &size)
                                              && GetTextMetrics(dc, &metrics);
                         if(previous) SelectObject(dc, previous);
                         if(!success) return {};
                         return RubyTextMetrics { float(size.cx), float(metrics.tmAscent), float(metrics.tmDescent) };
                     });
}

const std::optional<RubyLayout>& LyricPanel::GetRubyLayout(HDC dc, CRect rect, const LyricDataLine& line)
{
    RubyLayoutSettings settings;
    settings.width = float(rect.Width());
    settings.dpi = float(GetDeviceCaps(dc, LOGPIXELSY));
    settings.linegap = preferences::display::linegap();
    settings.alignment = preferences::display::text_alignment();
    GetObject(GetCurrentObject(dc, OBJ_FONT), sizeof(settings.font), &settings.font);
    return get_gdi_ruby_layout(dc, line, settings, m_gdi_ruby_cache, m_gdi_ruby_font, m_gdi_ruby_font_spec);
}

int LyricPanel::LyricLineHeight(HDC dc, CRect rect, const LyricDataLine& line)
{
    if(preferences::display::show_furigana() && !line.furigana.empty())
    {
        const auto& layout = GetRubyLayout(dc, rect, line);
        if(layout) return int(std::ceil(layout->height));
    }
    return ComputeWrappedLyricLineHeight(dc, rect, line.text);
}

int LyricPanel::LyricRubyBand(HDC dc, CRect rect, const LyricDataLine& line)
{
    if(preferences::display::show_furigana() && !line.furigana.empty())
    {
        const auto& layout = GetRubyLayout(dc, rect, line);
        if(layout) return int(std::ceil(layout->first_ruby_band));
    }
    return 0;
}

static bool draw_gdi_ruby(HDC dc,
                          CRect rect,
                          const RubyLayout& layout,
                          HFONT ruby_font,
                          int origin_y,
                          TextAlignment alignment)
{
    const int saved = SaveDC(dc);
    if(saved == 0) return false;
    IntersectClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
    SetTextAlign(dc, TA_LEFT | TA_BASELINE);
    TEXTMETRIC font_metrics = {};
    GetTextMetrics(dc, &font_metrics);
    const float top = float(origin_y - font_metrics.tmAscent);
    const HFONT base_font = HFONT(GetCurrentObject(dc, OBJ_FONT));
    bool success = true;
    for(const auto& row : layout.rows)
    {
        const float left = float(rect.left) + ruby_row_left(alignment, float(rect.Width()), row.width);
        for(const auto& run : row.runs)
        {
            SelectObject(dc, base_font);
            success &= TextOut(dc,
                               int(std::round(left + run.x + (run.width - run.base_metrics.width) / 2)),
                               int(std::round(top + row.baseline)),
                               run.base.data(),
                               int(run.base.size()))
                       != FALSE;
            if(!run.reading.empty())
            {
                SelectObject(dc, ruby_font);
                success &= TextOut(dc,
                                   int(std::round(left + run.x + (run.width - run.reading_metrics.width) / 2)),
                                   int(std::round(top + row.ruby_baseline)),
                                   run.reading.data(),
                                   int(run.reading.size()))
                           != FALSE;
            }
        }
    }
    RestoreDC(dc, saved);
    return success;
}

int LyricPanel::DrawLyricLine(HDC dc, CRect rect, const LyricDataLine& line, CPoint origin)
{
    if(!preferences::display::show_furigana() || line.furigana.empty())
        return DrawWrappedLyricLine(dc, rect, line.text, origin);
    const auto& layout = GetRubyLayout(dc, rect, line);
    if(!layout || !draw_gdi_ruby(dc, rect, *layout, m_gdi_ruby_font, origin.y, preferences::display::text_alignment()))
    {
        return DrawWrappedLyricLine(dc, rect, line.text, origin);
    }
    return int(std::ceil(layout->height));
}

static CPoint get_text_origin(CRect client_rect, TEXTMETRIC& font_metrics)
{
    const CPoint centre = client_rect.CenterPoint();
    LONG top_x = 0;
    LONG top_y = 0;
    switch(preferences::display::text_alignment())
    {
        case TextAlignment::MidCentre:
        case TextAlignment::TopCentre: top_x = centre.x; break;

        case TextAlignment::MidLeft:
        case TextAlignment::TopLeft: top_x = client_rect.left; break;

        case TextAlignment::MidRight:
        case TextAlignment::TopRight: top_x = client_rect.right; break;

        default: LOG_WARN("Unrecognised text alignment option"); return {};
    }

    switch(preferences::display::text_alignment())
    {
        case TextAlignment::MidCentre:
        case TextAlignment::MidLeft:
        case TextAlignment::MidRight: top_y = centre.y; break;

        case TextAlignment::TopCentre:
        case TextAlignment::TopLeft:
        case TextAlignment::TopRight: top_y = client_rect.top + font_metrics.tmAscent; break;

        default: LOG_WARN("Unrecognised text alignment option"); return {};
    }

    // NOTE: The drawing call uses the glyph baseline as the origin.
    //       We want our text to be perfectly vertically centered, so we need to offset it
    //       but the difference between the baseline and the vertical centre of the font.
    const int baseline_centre_correction = (font_metrics.tmAscent - font_metrics.tmDescent) / 2;
    top_y += baseline_centre_correction;
    return { top_x, top_y };
}

static bool is_text_top_aligned()
{
    switch(preferences::display::text_alignment())
    {
        case TextAlignment::TopCentre:
        case TextAlignment::TopLeft:
        case TextAlignment::TopRight: return true;

        case TextAlignment::MidCentre:
        case TextAlignment::MidLeft:
        case TextAlignment::MidRight: return false;

        default: LOG_WARN("Unrecognised text alignment option"); return false;
    }
}

void LyricPanel::DrawNoLyrics(HDC dc, CRect client_rect)
{
    if(m_now_playing == nullptr)
    {
        return;
    }

    // TODO: If we make this text configurable in future and we want to also show some text
    //       telling you that it didn't search because nothing was found, look into:
    //       metadb.h (in foo_SDK) -> metadb_display_field_provider
    //       which exists to let you hook into the title format process and add new fields.

    std::string artist = track_metadata(m_now_playing_info, "artist");
    std::string album = track_metadata(m_now_playing_info, "album");
    std::string title = track_metadata(m_now_playing_info, "title");

    int total_height = 0;
    std::tstring artist_line;
    std::tstring album_line;
    std::tstring title_line;
    if(!artist.empty())
    {
        artist_line = _T("Artist: ") + to_tstring(artist);
        total_height += ComputeWrappedLyricLineHeight(dc, client_rect, artist_line);
    }
    if(!album.empty())
    {
        album_line = _T("Album: ") + to_tstring(album);
        total_height += ComputeWrappedLyricLineHeight(dc, client_rect, album_line);
    }
    if(!title.empty())
    {
        title_line = _T("Title: ") + to_tstring(title);
        total_height += ComputeWrappedLyricLineHeight(dc, client_rect, title_line);
    }

    TEXTMETRIC font_metrics = {};
    WIN32_OP_D(GetTextMetrics(dc, &font_metrics))
    CPoint origin = get_text_origin(client_rect, font_metrics);
    if(!is_text_top_aligned())
    {
        origin.y -= total_height / 2;
    }

    if(!artist_line.empty())
    {
        origin.y += DrawWrappedLyricLine(dc, client_rect, artist_line, origin);
    }
    if(!album_line.empty())
    {
        origin.y += DrawWrappedLyricLine(dc, client_rect, album_line, origin);
    }
    if(!title_line.empty())
    {
        origin.y += DrawWrappedLyricLine(dc, client_rect, title_line, origin);
    }

    std::optional<std::string> progress_msg = get_autosearch_progress_message();
    if(progress_msg.has_value())
    {
        std::tstring progress_text = to_tstring(progress_msg.value());
        origin.y += DrawWrappedLyricLine(dc, client_rect, progress_text, origin);
    }
    else if(m_auto_search_avoided_reason != SearchAvoidanceReason::Allowed)
    {
        // We specifically only consider the avoidance reason if we *don't* have a progress
        // message. So the `else` is important in the `else if` above.
        // This is because "avoiding" a search just means we don't search *remote* sources.
        // We always search local sources. There's no point in skipping an attempt to load
        // a file from disk (or load data from a metadata tag).

        const double search_avoided_msg_seconds = 15.0;
        // A "tick" here means "100-nanoseconds"
        uint64_t search_avoided_msg_ticks = static_cast<uint64_t>(search_avoided_msg_seconds * 10'000'000);
        uint64_t ticks_since_search_avoided = filetimestamp_from_system_timer() - m_auto_search_avoided_timestamp;
        if(ticks_since_search_avoided < search_avoided_msg_ticks)
        {
            origin.y += DrawWrappedLyricLine(dc, client_rect, _T(""), origin);
            switch(m_auto_search_avoided_reason)
            {
                case SearchAvoidanceReason::RepeatedFailures:
                {
                    origin.y += DrawWrappedLyricLine(dc,
                                                     client_rect,
                                                     _T("Auto-search skipped: search failed too many times."),
                                                     origin);
                    origin.y += DrawWrappedLyricLine(dc,
                                                     client_rect,
                                                     _T("Manually request a lyrics search to try again."),
                                                     origin);
                }
                break;

                case SearchAvoidanceReason::MarkedInstrumental:
                {
                    origin.y += DrawWrappedLyricLine(
                        dc,
                        client_rect,
                        _T("Auto-search skipped: track was explicitly marked 'instrumental'"),
                        origin);
                    origin.y += DrawWrappedLyricLine(dc,
                                                     client_rect,
                                                     _T("Manually request a lyrics search to clear that status."),
                                                     origin);
                }
                break;

                case SearchAvoidanceReason::MatchesSkipFilter:
                {
                    origin.y += DrawWrappedLyricLine(dc,
                                                     client_rect,
                                                     _T("Auto-search skipped: track matched the skip filter."),
                                                     origin);
                }
                break;

                case SearchAvoidanceReason::Allowed: // fallthrough
                default: LOG_WARN("Unrecognised search avoidance reason when rendering no-lyrics"); break;
            }
        }
    }
}

void LyricPanel::DrawUntimedLyrics(HDC dc, CRect client_area)
{
    const auto& lyrics = display_lyrics();
    double track_fraction = 0.0;
    if(preferences::display::scroll_type() == LineScrollType::Automatic)
    {
        const PlaybackTimeInfo playback_time = get_playback_time();
        track_fraction = playback_time.current_time / playback_time.track_length;
    }

    TEXTMETRIC font_metrics = {};
    WIN32_OP_D(GetTextMetrics(dc, &font_metrics))

    const int total_height = std::accumulate(lyrics.lines.begin(),
                                             lyrics.lines.end(),
                                             0,
                                             [this, dc, client_area](int x, const LyricDataLine& line)
                                             { return x + LyricLineHeight(dc, client_area, line); });

    const int first_band = LyricRubyBand(dc, client_area, lyrics.lines.front());
    const auto& last_line = lyrics.lines.back();
    int last_baseline_offset = LyricLineHeight(dc, client_area, last_line) - font_metrics.tmHeight
                               - preferences::display::linegap();
    if(preferences::display::show_furigana() && !last_line.furigana.empty())
    {
        const auto& layout = GetRubyLayout(dc, client_area, last_line);
        if(layout) last_baseline_offset = int(std::round(layout->rows.back().baseline)) - font_metrics.tmAscent;
    }
    const int total_scrollable_height = std::max(0,
                                                 total_height - LyricLineHeight(dc, client_area, last_line)
                                                     + last_baseline_offset - first_band);

    CPoint origin = get_text_origin(client_area, font_metrics);
    if(is_text_top_aligned() && reserve_generated_band())
        origin.y += LyricRubyBand(dc, client_area, generated_reading_band_probe());
    if(!is_text_top_aligned() || reserve_generated_band()) origin.y -= first_band;
    origin.y -= (int)(track_fraction * total_scrollable_height);

    // clang-format off: Don't wrap the calculation lines, even if they're too long
    // NOTE: We support the manual scroll distance here so that people can offset
    //       the default automated scrolling (which is often significantly wrong)
    //       We want to restrict it to:
    //
    //       1) Not scroll completely off the top of the panel ("minimum" scroll):
    //          bottom_baseline_y >= ascent
    //          top_baseline_y + total_scrollable_height >= ascent
    //          top_baseline_y >= ascent - total_scrollable_height
    //          origin_y - (fraction * total_scrollable_height) + m_manual_scroll_distance >= ascent - total_scrollable_height
    //          m_manual_scroll_distance >= ascent - total_scrollable_height - (origin_y - (fraction * total_scrollable_height))
    //       2) Not scroll completely off the bottom of the panel ("maximum" scroll)
    //          top_baseline_y <= panel_height  ("maximum" scroll)
    //          origin_y - (fraction * total_scrollable_height) + m_manual_scroll_distance <= panel_height
    //          m_manual_scroll_distance <= panel_height - (origin_y - (fraction * total_scrollable_height))
    //
    //       and recall that we've already subtracted fraction*total_scrollable_height from origin_y above,
    //       so we don't need to do it again below, we just use the origin value as-is.
    // clang-format on
    const int last_band = LyricRubyBand(dc, client_area, last_line);
    const int min_scroll = font_metrics.tmAscent + last_band - total_scrollable_height - first_band - origin.y;
    const int max_scroll = client_area.Height() - origin.y;
    origin.y += clamp_manual_scroll(min_scroll, max_scroll);

    for(const LyricDataLine& line : lyrics.lines)
    {
        int wrapped_line_height = DrawLyricLine(dc, client_area, line, origin);
        if(wrapped_line_height <= 0)
        {
            LOG_WARN("Failed to draw unsynced text: %d", GetLastError());
            StopTimer();
            break;
        }
        origin.y += wrapped_line_height;
    }
}

struct LyricScrollPosition
{
    int active_line_index;
    double next_line_scroll_factor; // How far away from the active line (and towards the next line) we should be
                                    // scrolled. Values are in the range [0,1]
};

static LyricScrollPosition get_scroll_position(const LyricData& lyrics, double current_time, double scroll_duration)
{
    int active_line_index = -1;
    int lyric_line_count = static_cast<int>(lyrics.lines.size());
    while((active_line_index + 1 < lyric_line_count) && (current_time > lyrics.LineTimestamp(active_line_index + 1)))
    {
        active_line_index++;
    }

    const double active_line_time = lyrics.LineTimestamp(active_line_index);
    const double next_line_time = lyrics.LineTimestamp(active_line_index + 1);

    const double scroll_start_time = std::max(active_line_time, next_line_time - scroll_duration);
    const double scroll_end_time = next_line_time;

    double next_line_scroll_factor = lerp_inverse_clamped(scroll_start_time, scroll_end_time, current_time);
    return { active_line_index, next_line_scroll_factor };
}

void LyricPanel::DrawTimestampedLyrics(HDC dc, CRect client_area)
{
    const auto& lyrics = display_lyrics();
    // NOTE: The drawing call uses the glyph baseline as the origin.
    //       We want our text to be perfectly vertically centered, so we need to offset it
    //       but the difference between the baseline and the vertical centre of the font.
    TEXTMETRIC font_metrics = {};
    WIN32_OP_D(GetTextMetrics(dc, &font_metrics))

    t_ui_color past_text_colour = preferences::display::past_text_colour();
    t_ui_color main_text_colour = preferences::display::main_text_colour();
    t_ui_color hl_colour = preferences::display::highlight_colour();

    const PlaybackTimeInfo playback_time = get_playback_time();
    const double scroll_time = preferences::display::scroll_time_seconds();
    const LyricScrollPosition scroll = get_scroll_position(lyrics, playback_time.current_time, scroll_time);

    const double fade_duration = preferences::display::highlight_fade_seconds();
    const LyricScrollPosition fade = get_scroll_position(lyrics, playback_time.current_time, fade_duration);

    int text_height_above_active_line = 0;
    int active_line_height = 0;
    if(scroll.active_line_index >= 0)
    {
        for(int i = 0; i < scroll.active_line_index; i++)
        {
            text_height_above_active_line += LyricLineHeight(dc, client_area, lyrics.lines[i]);
        }
        active_line_height = LyricLineHeight(dc, client_area, lyrics.lines[scroll.active_line_index]);
    }

    const int active_band = scroll.active_line_index >= 0
                                ? LyricRubyBand(dc, client_area, lyrics.lines[scroll.active_line_index])
                                : 0;
    const int next_band = scroll.active_line_index + 1 < int(lyrics.lines.size())
                              ? LyricRubyBand(dc, client_area, lyrics.lines[scroll.active_line_index + 1])
                              : 0;
    if(!is_text_top_aligned() || reserve_generated_band()) active_line_height += next_band - active_band;
    int next_line_scroll = (int)((double)active_line_height * scroll.next_line_scroll_factor);
    CPoint origin = get_text_origin(client_area, font_metrics);
    origin.y -= text_height_above_active_line + next_line_scroll;
    if(is_text_top_aligned() && reserve_generated_band())
        origin.y += LyricRubyBand(dc, client_area, generated_reading_band_probe());
    if(!is_text_top_aligned() || reserve_generated_band()) origin.y -= active_band;

    const int lyric_line_count = static_cast<int>(lyrics.lines.size());
    for(int line_index = 0; line_index < lyric_line_count; line_index++)
    {
        const LyricDataLine& line = lyrics.lines[line_index];
        if(line_index == scroll.active_line_index)
        {
            t_ui_color colour = lerp(hl_colour, past_text_colour, fade.next_line_scroll_factor);
            SetTextColor(dc, colour);
        }
        else if(line_index == scroll.active_line_index + 1)
        {
            t_ui_color colour = lerp(main_text_colour, hl_colour, fade.next_line_scroll_factor);
            SetTextColor(dc, colour);
        }
        else if(line_index < scroll.active_line_index)
        {
            SetTextColor(dc, past_text_colour);
        }
        else
        {
            SetTextColor(dc, main_text_colour);
        }

        int wrapped_line_height = DrawLyricLine(dc, client_area, line, origin);
        if(wrapped_line_height == 0)
        {
            LOG_ERROR("Failed to draw synced text");
            StopTimer();
            break;
        }

        origin.y += wrapped_line_height;
    }
}

void LyricPanel::OnPaint(CDCHandle)
{
    // As suggested in this article: https://docs.microsoft.com/en-us/previous-versions/ms969905(v=msdn.10)
    // We get flickering if we draw everything to the UI directly, so instead we render everything to a back buffer
    // and then blit the whole thing to the screen at the end.
    PAINTSTRUCT paintstruct;
    HDC front_buffer = BeginPaint(&paintstruct);

    CRect client_rect;
    WIN32_OP_D(GetClientRect(&client_rect))

    if(m_background_img.valid())
    {
        BITMAPINFO bmp = {};
        bmp.bmiHeader.biSize = sizeof(bmp.bmiHeader);
        bmp.bmiHeader.biWidth = m_background_img.width;

        // Positive for origin in bottom-left, negative for origin in top-left
        bmp.bmiHeader.biHeight = -m_background_img.height;

        bmp.bmiHeader.biPlanes = 1;
        bmp.bmiHeader.biBitCount = 32;
        bmp.bmiHeader.biCompression = BI_RGB;
        int scan_lines_copied = StretchDIBits(m_back_buffer,
                                              client_rect.left,
                                              client_rect.top,
                                              client_rect.Width(),
                                              client_rect.Height(),
                                              0,
                                              0,
                                              m_background_img.width,
                                              m_background_img.height,
                                              m_background_img.pixels,
                                              &bmp,
                                              DIB_RGB_COLORS,
                                              SRCCOPY);
        if(scan_lines_copied == 0)
        {
            LOG_WARN("Failed to draw background gradient");
        }
    }
    else
    {
        const t_ui_color bg_colour = defaultui::background_colour();
        HBRUSH bg_brush = CreateSolidBrush(bg_colour);
        FillRect(m_back_buffer, &client_rect, bg_brush);
        DeleteObject(bg_brush);
    }

    SelectObject(m_back_buffer, preferences::display::font());
    COLORREF color_result = SetTextColor(m_back_buffer, preferences::display::main_text_colour());
    if(color_result == CLR_INVALID)
    {
        LOG_WARN("Failed to set text colour: %d", GetLastError());
    }

    UINT horizontal_alignment = 0;
    switch(preferences::display::text_alignment())
    {
        case TextAlignment::MidCentre:
        case TextAlignment::TopCentre: horizontal_alignment = TA_CENTER; break;

        case TextAlignment::MidLeft:
        case TextAlignment::TopLeft: horizontal_alignment = TA_LEFT; break;

        case TextAlignment::MidRight:
        case TextAlignment::TopRight: horizontal_alignment = TA_RIGHT; break;

        default: LOG_WARN("Unrecognised text alignment option"); break;
    }
    UINT align_result = SetTextAlign(m_back_buffer, TA_BASELINE | horizontal_alignment);
    if(align_result == GDI_ERROR)
    {
        LOG_WARN("Failed to set text alignment: %d", GetLastError());
    }
    if(m_lyrics.IsEmpty())
    {
        DrawNoLyrics(m_back_buffer, client_rect);
    }
    else if(m_lyrics.IsTimestamped() && (preferences::display::scroll_type() == LineScrollType::Automatic))
    {
        DrawTimestampedLyrics(m_back_buffer, client_rect);
    }
    else // We have lyrics, but no timestamps
    {
        DrawUntimedLyrics(m_back_buffer, client_rect);
    }

    BitBlt(front_buffer,
           client_rect.left,
           client_rect.top,
           client_rect.Width(),
           client_rect.Height(),
           m_back_buffer,
           0,
           0,
           SRCCOPY);
    EndPaint(&paintstruct);
}

void LyricPanel::OnContextMenu(CWindow window, CPoint point)
{
    if(is_panel_ui_in_edit_mode())
    {
        // NOTE: When edit-mode is enabled then we want the default behaviour for allowing users
        //       to change this panel, so we mark the message as unhandled and let foobar's default
        //       handling take care of it for us.
        SetMsgHandled(FALSE);
        return;
    }

    // handle the context menu key case - center the menu
    if(point == CPoint(-1, -1))
    {
        CRect rc;
        WIN32_OP(window.GetWindowRect(&rc))
        point = rc.CenterPoint();
    }

    try
    {
        UINT disabled_without_nowplaying = (m_now_playing == nullptr) ? MF_GRAYED : 0;
        UINT disabled_without_lyrics = m_lyrics.IsEmpty() ? MF_GRAYED : 0;
        UINT disabled_without_timestamps = m_lyrics.IsTimestamped() ? 0 : MF_GRAYED;
        enum
        {
            ID_SEARCH_LYRICS = 1,
            ID_SEARCH_LYRICS_MANUAL,
            ID_SAVE_LYRICS,
            ID_SHOW_LYRIC_INFO,
            ID_PREFERENCES,
            ID_EDIT_LYRICS,
            ID_OPEN_FILE_DIR,
            ID_AUTO_MARK_INSTRUMENTAL,
            ID_AUTO_REMOVE_EXTRA_SPACES,
            ID_AUTO_REMOVE_EXTRA_BLANK_LINES,
            ID_AUTO_REMOVE_ALL_BLANK_LINES,
            ID_AUTO_REPLACE_XML_CHARS,
            ID_AUTO_RESET_CAPITALISATION,
            ID_AUTO_FIX_MALFORMED_TIMESTAMPS,
            ID_AUTO_REMOVE_TIMESTAMPS,
            ID_AUTO_REMOVE_SURROUNDING_SPACE,
            ID_DELETE_CURRENT_LYRICS,
            ID_OPEN_EXTERNAL_WINDOW,
            ID_GENERATE_FURIGANA,
            ID_FURIGANA_ENABLED,
            ID_CMD_COUNT,
        };

        // clang-format off: Don't wrap long menu lines
        CMenu menu_edit = nullptr;
        WIN32_OP(menu_edit.CreatePopupMenu())
        AppendMenu(menu_edit, MF_STRING | disabled_without_nowplaying, ID_AUTO_MARK_INSTRUMENTAL, _T("Mark as instrumental"));
        AppendMenu(menu_edit, MF_SEPARATOR, 0, nullptr);
        AppendMenu(menu_edit, MF_STRING | disabled_without_nowplaying | disabled_without_lyrics, ID_AUTO_REPLACE_XML_CHARS, _T("Replace &&-named HTML characters"));
        AppendMenu(menu_edit, MF_STRING | disabled_without_nowplaying | disabled_without_lyrics, ID_AUTO_REMOVE_EXTRA_SPACES, _T("Remove repeated spaces"));
        AppendMenu(menu_edit, MF_STRING | disabled_without_nowplaying | disabled_without_lyrics, ID_AUTO_REMOVE_SURROUNDING_SPACE, _T("Remove surrounding whitespace from each line"));
        AppendMenu(menu_edit, MF_STRING | disabled_without_nowplaying | disabled_without_lyrics, ID_AUTO_REMOVE_EXTRA_BLANK_LINES, _T("Remove repeated blank lines"));
        AppendMenu(menu_edit, MF_STRING | disabled_without_nowplaying | disabled_without_lyrics, ID_AUTO_REMOVE_ALL_BLANK_LINES, _T("Remove all blank lines"));
        AppendMenu(menu_edit, MF_STRING | disabled_without_nowplaying | disabled_without_lyrics, ID_AUTO_RESET_CAPITALISATION, _T("Reset capitalisation"));
        AppendMenu(menu_edit, MF_STRING | disabled_without_nowplaying | disabled_without_lyrics | disabled_without_timestamps, ID_AUTO_FIX_MALFORMED_TIMESTAMPS, _T("Fix malformed timestamps"));
        AppendMenu(menu_edit, MF_STRING | disabled_without_nowplaying | disabled_without_lyrics | disabled_without_timestamps, ID_AUTO_REMOVE_TIMESTAMPS, _T("Remove timestamps"));
        AppendMenu(menu_edit, MF_SEPARATOR, 0, nullptr);
        AppendMenu(menu_edit, MF_STRING | disabled_without_nowplaying | disabled_without_lyrics, ID_DELETE_CURRENT_LYRICS, _T("Delete current lyrics"));

        CMenu menu = nullptr;
        WIN32_OP(menu.CreatePopupMenu())
        AppendMenu(menu, MF_STRING | disabled_without_nowplaying, ID_SEARCH_LYRICS, _T("Search for lyrics"));
        AppendMenu(menu, MF_STRING | disabled_without_nowplaying, ID_SEARCH_LYRICS_MANUAL, _T("Search for lyrics (manually)"));
        AppendMenu(menu, MF_STRING | disabled_without_nowplaying | disabled_without_lyrics, ID_SAVE_LYRICS, _T("Save lyrics"));
        AppendMenu(menu, MF_STRING | disabled_without_nowplaying | disabled_without_lyrics, ID_SHOW_LYRIC_INFO, _T("About current lyrics"));
        AppendMenu(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenu(menu, MF_STRING | disabled_without_nowplaying, ID_EDIT_LYRICS, _T("Edit lyrics"));
        const auto generation_service = furigana_generation::service();
        AppendMenu(menu, MF_STRING | (preferences::furigana::enabled() ? MF_CHECKED : 0), ID_FURIGANA_ENABLED, _T("Enable furigana"));
        const bool generation_ready = generation_service && furigana_generation::active()
                                      && generation_service->status().dictionary == furigana_generation::DictionaryState::Ready;
        AppendMenu(menu, MF_STRING | (!preferences::furigana::enabled() ? MF_GRAYED : generation_ready ? disabled_without_nowplaying | disabled_without_lyrics | (m_lyrics.has_kana_metadata ? MF_GRAYED : 0) : 0),
                   ID_GENERATE_FURIGANA, generation_ready ? _T("Generate furigana for these lyrics") : _T("Set up generated furigana..."));
        AppendMenu(menu, MF_STRING | MF_POPUP, (UINT_PTR)menu_edit.m_hMenu, _T("Auto-edit lyrics"));
        AppendMenu(menu, MF_STRING, ID_OPEN_EXTERNAL_WINDOW, _T("Open external window (experimental)"));
        AppendMenu(menu, MF_STRING | disabled_without_nowplaying | disabled_without_lyrics, ID_OPEN_FILE_DIR, _T("Open file location"));
        AppendMenu(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenu(menu, MF_STRING, ID_PREFERENCES, _T("Preferences"));

        CMenuDescriptionHybrid menudesc(m_hWnd);
        menudesc.Set(ID_SEARCH_LYRICS, "Start a completely new search for lyrics");
        menudesc.Set(ID_SEARCH_LYRICS_MANUAL, "Start a new search for lyrics with customisable search terms and multiple results");
        menudesc.Set(ID_SAVE_LYRICS, "Save the current lyrics, even if they would not be auto-saved");
        menudesc.Set(ID_SHOW_LYRIC_INFO, "Show extra info about this track's lyrics");
        menudesc.Set(ID_PREFERENCES, "Open the OpenLyrics preferences page");
        menudesc.Set(ID_EDIT_LYRICS, "Open the lyric editor with the current lyrics");
        menudesc.Set(ID_OPEN_FILE_DIR, "Open explorer to the location of the lyrics file");
        menudesc.Set(ID_AUTO_MARK_INSTRUMENTAL, "Remove existing lyrics and skip future automated lyric searches");
        menudesc.Set(ID_AUTO_REPLACE_XML_CHARS, "Replace &-encoded named HTML characters (e.g &lt;) with the characters they represent (e.g <)");
        menudesc.Set(ID_AUTO_REMOVE_EXTRA_SPACES, "Replace sequences of multiple whitespace characters with a single space");
        menudesc.Set(ID_AUTO_REMOVE_EXTRA_BLANK_LINES, "Replace sequences of multiple empty lines with just a single empty line");
        menudesc.Set(ID_AUTO_REMOVE_ALL_BLANK_LINES, "Remove all empty lines");
        menudesc.Set(ID_AUTO_RESET_CAPITALISATION, "Reset capitalisation of each line so that only the first character is upper case");
        menudesc.Set(ID_AUTO_FIX_MALFORMED_TIMESTAMPS, "Fix timestamps that are slightly malformed so that they're recognised as timestamps and not shown in the text");
        menudesc.Set(ID_AUTO_REMOVE_TIMESTAMPS, "Remove timestamps, changing from synced lyrics to unsynced lyrics");
        menudesc.Set(ID_AUTO_REMOVE_SURROUNDING_SPACE, "Remove excess whitespace surrounding each line of lyrics");
        // clang-format on

        std::optional<LyricData> updated_lyrics;
        int cmd = menu.TrackPopupMenu(TPM_RIGHTBUTTON | TPM_NONOTIFY | TPM_RETURNCMD,
                                      point.x,
                                      point.y,
                                      menudesc,
                                      nullptr);
        switch(cmd)
        {
            case ID_OPEN_EXTERNAL_WINDOW:
            {
                SpawnExternalLyricWindow();
            }
            break;
            case ID_SEARCH_LYRICS:
            {
                if(m_now_playing == nullptr) break;

                current_lyrics::clear(m_now_playing, m_now_playing_info, "manual_search");
                const bool ignore_search_avoidance = true;
                initiate_lyrics_autosearch(m_now_playing, m_now_playing_info, ignore_search_avoidance);
            }
            break;

            case ID_SEARCH_LYRICS_MANUAL:
            {
                if(m_now_playing == nullptr) break;

                SpawnManualLyricSearch(m_now_playing, m_now_playing_info);
            }
            break;

            case ID_SAVE_LYRICS:
            {
                if(m_now_playing == nullptr) break;

                if(m_lyrics.IsEmpty())
                {
                    LOG_INFO("Attempt to manually save empty lyrics, ignoring...");
                    break;
                }

                try
                {
                    const bool allow_overwrite = true;
                    io::save_lyrics(m_now_playing, m_now_playing_info, m_lyrics, allow_overwrite);
                    current_lyrics::accept_processed(m_lyrics, m_now_playing, m_now_playing_info,
                                                    current_lyrics::capture_epoch(m_now_playing, m_now_playing_info));
                }
                catch(const std::exception& e)
                {
                    LOG_ERROR("Failed to complete manually requested lyric save: %s", e.what());
                }
            }
            break;

            case ID_SHOW_LYRIC_INFO:
            {
                const char* dialog_title = "Lyric info";
                const std::string info = get_lyric_metadata_string(m_lyrics, m_now_playing_info);
                popup_message::g_show(info.c_str(), dialog_title);
            }
            break;

            case ID_PREFERENCES:
            {
                ui_control::get()->show_preferences(GUID_PREFERENCES_PAGE_ROOT);
            }
            break;

            case ID_FURIGANA_ENABLED: preferences::furigana::set_enabled(!preferences::furigana::enabled()); break;

            case ID_GENERATE_FURIGANA:
            {
                if(!preferences::furigana::enabled()) break;
                const auto service = furigana_generation::service();
                if(!service || !furigana_generation::active()
                   || service->status().dictionary != furigana_generation::DictionaryState::Ready)
                    furigana_generation::show_preferences();
                else
                {
                    // Share the explicit language choice across windows displaying this track.
                    for(auto* panel : g_active_panels)
                        if(panel->m_now_playing == m_now_playing)
                        {
                            panel->m_force_japanese = true;
                            panel->request_generated_furigana();
                        }
                }
            }
            break;

            case ID_EDIT_LYRICS:
            {
                if(m_now_playing == nullptr) break;

                SpawnLyricEditor(m_lyrics, m_now_playing, m_now_playing_info);
            }
            break;

            case ID_OPEN_FILE_DIR:
            {
                if(m_now_playing == nullptr) break;

                LyricSourceBase* source = nullptr;
                if(m_lyrics.save_source.has_value())
                {
                    source = &LyricSourceBase::get(m_lyrics.save_source.value());
                }

                if((source == nullptr) || source->is_dummy())
                {
                    LyricSourceBase* originating_source = &LyricSourceBase::get(m_lyrics.source_id);
                    if((originating_source != nullptr) && originating_source->is_local())
                    {
                        source = originating_source;
                    }
                }

                std::tstring pathstr;
                if((source != nullptr) && !source->is_dummy())
                {
                    pathstr = source->get_file_path(m_now_playing, m_lyrics);
                }

                if(pathstr.empty())
                {
                    popup_message::g_complain("The selected track does not have any lyrics stored locally");
                }
                else
                {
                    // Truncate the string at the last directory separator to get a directory path
                    for(size_t i = pathstr.length(); i > 0; i--)
                    {
                        if(pathstr[i] == _T('\\'))
                        {
                            pathstr = pathstr.substr(0, i);
                            break;
                        }
                    }

                    // Passing nullptr as the operation invokes the default "verb" for that object (as if the user had
                    // double-clicked on it in explorer).
                    // See Raymond Chen's "The default verb is not necessarily 'open'":
                    // https://devblogs.microsoft.com/oldnewthing/20070430-00/?p=27063
                    // This is important to ensure that the directory is opened in the default file explorer,
                    // if users have defined one other than Windows Explorer
                    // (e.g https://github.com/derceg/explorerplusplus)
                    HINSTANCE exec_result = ShellExecute(m_hWnd,
                                                         nullptr,
                                                         pathstr.c_str(),
                                                         nullptr,
                                                         nullptr,
                                                         SW_SHOWNORMAL);
                    if(exec_result <= HINSTANCE(32))
                    {
                        LOG_WARN("Failed to open lyric file directory: %d", exec_result);
                    }
                }
            }
            break;

            case ID_AUTO_MARK_INSTRUMENTAL:
            {
                if(m_now_playing == nullptr) break;
                metrics::log_used_mark_instrumental();

                std::string msg = "This will delete the lyrics stored locally for the current track ";
                std::string track_str = get_track_friendly_string(m_now_playing_info);
                if(!track_str.empty())
                {
                    msg += "(" + track_str + ") ";
                }
                msg += "and mark the track as instrumental. OpenLyrics will no longer search for lyrics for this track "
                       "automatically so it will not show any lyrics for this track until you explicitly request a "
                       "search for it.\n\nAre you sure you want to proceed?";
                popup_message_v3::query_t query = {};
                query.title = "Confirm delete & mark as instrumental";
                query.msg = msg.c_str();
                query.buttons = popup_message_v3::buttonYes | popup_message_v3::buttonNo;
                query.defButton = popup_message_v3::buttonNo;
                query.icon = popup_message_v3::iconWarning;
                uint32_t popup_result = popup_message_v3::get()->show_query_modal(query);
                if(popup_result != popup_message_v3::buttonYes)
                {
                    break;
                }

                LOG_INFO("Marking current track as instrumental from the panel context menu");
                if(!m_lyrics.IsEmpty())
                {
                    io::delete_saved_lyrics(m_now_playing, m_lyrics);
                }
                search_avoidance_force_by_mark_instrumental(m_now_playing, m_now_playing_info);
                current_lyrics::clear(m_now_playing, m_now_playing_info, "instrumental");
            }
            break;

            case ID_AUTO_REMOVE_EXTRA_SPACES:
            {
                updated_lyrics = auto_edit::RunAutoEdit(AutoEditType::RemoveRepeatedSpaces,
                                                        m_lyrics,
                                                        m_now_playing_info);
            }
            break;

            case ID_AUTO_REMOVE_EXTRA_BLANK_LINES:
            {
                updated_lyrics = auto_edit::RunAutoEdit(AutoEditType::RemoveRepeatedBlankLines,
                                                        m_lyrics,
                                                        m_now_playing_info);
            }
            break;

            case ID_AUTO_REMOVE_ALL_BLANK_LINES:
            {
                updated_lyrics = auto_edit::RunAutoEdit(AutoEditType::RemoveAllBlankLines,
                                                        m_lyrics,
                                                        m_now_playing_info);
            }
            break;

            case ID_AUTO_REPLACE_XML_CHARS:
            {
                updated_lyrics = auto_edit::RunAutoEdit(AutoEditType::ReplaceHtmlEscapedChars,
                                                        m_lyrics,
                                                        m_now_playing_info);
            }
            break;

            case ID_AUTO_RESET_CAPITALISATION:
            {
                updated_lyrics = auto_edit::RunAutoEdit(AutoEditType::ResetCapitalisation,
                                                        m_lyrics,
                                                        m_now_playing_info);
            }
            break;

            case ID_AUTO_FIX_MALFORMED_TIMESTAMPS:
            {
                updated_lyrics = auto_edit::RunAutoEdit(AutoEditType::FixMalformedTimestamps,
                                                        m_lyrics,
                                                        m_now_playing_info);
            }
            break;

            case ID_AUTO_REMOVE_TIMESTAMPS:
            {
                if(m_now_playing == nullptr) break;

                LOG_INFO("Removing persisted lyrics and re-saving them without timestamps");
                io::delete_saved_lyrics(m_now_playing, m_lyrics);
                updated_lyrics = auto_edit::RunAutoEdit(AutoEditType::RemoveTimestamps, m_lyrics, m_now_playing_info);
            }
            break;

            case ID_AUTO_REMOVE_SURROUNDING_SPACE:
            {
                updated_lyrics = auto_edit::RunAutoEdit(AutoEditType::RemoveSurroundingWhitespace,
                                                        m_lyrics,
                                                        m_now_playing_info);
            }
            break;

            case ID_DELETE_CURRENT_LYRICS:
            {
                if(m_now_playing == nullptr) break;

                std::string msg = "This will delete the lyrics stored locally for the current track ";
                std::string track_str = get_track_friendly_string(m_now_playing_info);
                if(!track_str.empty())
                {
                    msg += "(" + track_str + ")";
                }
                msg += "'\n\nThis operation cannot be undone. Are you sure you want to proceed?";
                popup_message_v3::query_t query = {};
                query.title = "Confirm delete";
                query.msg = msg.c_str();
                query.buttons = popup_message_v3::buttonYes | popup_message_v3::buttonNo;
                query.defButton = popup_message_v3::buttonNo;
                query.icon = popup_message_v3::iconWarning;
                uint32_t popup_result = popup_message_v3::get()->show_query_modal(query);
                if(popup_result != popup_message_v3::buttonYes)
                {
                    break;
                }

                LOG_INFO("Removing current track lyrics from the panel context menu");
                bool deleted = io::delete_saved_lyrics(m_now_playing, m_lyrics);
                if(deleted)
                {
                    current_lyrics::clear(m_now_playing, m_now_playing_info, "deleted");
                }
            }
            break;

            case 0: break; // Do nothing, the user clicked away

            default:
            {
                LOG_ERROR("Unrecognised auto-edit ID: %d", cmd);
            }
            break;
        }

        if(updated_lyrics.has_value())
        {
            announce_lyric_update({
                std::move(updated_lyrics.value()),
                m_now_playing,
                m_now_playing_info,
                LyricUpdate::Type::Edit,
                {}, current_lyrics::capture_epoch(m_now_playing, m_now_playing_info),
            });
        }
    }
    catch(std::exception const& e)
    {
        LOG_ERROR("Failed to create OpenLyrics context menu: %s", e.what());
    }
}

void LyricPanel::OnDoubleClick(UINT /*virtualKeys*/, CPoint /*cursorPos*/)
{
    if(m_now_playing == nullptr) return;

    SpawnLyricEditor(m_lyrics, m_now_playing, m_now_playing_info);
}

LRESULT LyricPanel::OnMouseWheel(UINT /*virtualKeys*/, short rotation, CPoint /*point*/)
{
    // NOTE: WHEEL_DELTA is defined to be 120
    // rotation > 0 (usually 120) means we scrolled up
    // rotation < 0 (usually -120) means we scrolled down
    double scroll_ticks = double(rotation) / double(WHEEL_DELTA);

    RECT fake_client_area = {};
    int one_line_height = ComputeWrappedLyricLineHeight(m_back_buffer, fake_client_area, _T(""));
    m_manual_scroll_distance += int(scroll_ticks * one_line_height);

    Invalidate();

    // We only actually support scrolling on unsynced lyrics
    if(!m_lyrics.IsTimestamped())
    {
        metrics::log_used_manual_scroll();
    }
    return 0;
}

void LyricPanel::OnMouseMove(UINT /*virtualKeys*/, CPoint point)
{
    if(m_manual_scroll_start.has_value())
    {
        const int scroll_delta = point.y - m_manual_scroll_start.value().y;
        m_manual_scroll_distance += scroll_delta;
        m_manual_scroll_start = point;
        Invalidate();

        // We only actually support scrolling on unsynced lyrics
        if(!m_lyrics.IsTimestamped())
        {
            metrics::log_used_manual_scroll();
        }
    }
}

void LyricPanel::OnLMBDown(UINT /*virtualKeys*/, CPoint point)
{
    m_manual_scroll_start = point;
    SetCapture();
}

void LyricPanel::OnLMBUp(UINT /*virtualKeys*/, CPoint /*point*/)
{
    m_manual_scroll_start.reset();
    ReleaseCapture();
}

void LyricPanel::StartTimer()
{
    if(m_timerRunning) return;
    m_timerRunning = true;

    UINT_PTR result = SetTimer(m_panel_update_timer, 16, nullptr);
    if(result != m_panel_update_timer)
    {
        LOG_WARN("Unexpected timer result when starting playback timer");
    }
}

int LyricPanel::clamp_manual_scroll(int minimum, int maximum)
{
    m_manual_scroll_distance = std::clamp(m_manual_scroll_distance, minimum, std::max(minimum, maximum));
    return m_manual_scroll_distance;
}

#if MVTF_TESTS_ENABLED
#include "ruby_test.h"

MVTF_TEST(furigana_gdi_offscreen_rendering)
{
    constexpr int width = 600;
    constexpr int height = 1920;
    HDC dc = CreateCompatibleDC(nullptr);
    ASSERT(dc != nullptr);
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* memory = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &memory, nullptr, 0);
    ASSERT(bitmap != nullptr);
    HGDIOBJ old_bitmap = SelectObject(dc, bitmap);
    memset(memory, 255, width * height * 4);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(30, 70, 120));
    RubyLayoutCache cache;
    CFont ruby_font;
    LOGFONT ruby_spec = {};
    const auto embedded_line = ruby_test_line();
    const auto generated_line = generated_ruby_test_line();
    bool success = true;
    for(int i = 0; i < 6; ++i)
    {
        const auto& line = i == 2 || i == 5 ? generated_line : embedded_line;
        RubyLayoutSettings settings;
        settings.width = i < 3 ? 540.0f : 160.0f;
        settings.dpi = i < 3 ? 96.0f : 144.0f;
        settings.linegap = 4;
        settings.alignment = TextAlignment(i);
        settings.font.lfHeight = i < 3 ? -24 : -36;
        settings.font.lfCharSet = DEFAULT_CHARSET;
        _tcscpy_s(settings.font.lfFaceName,
                  i == 1   ? _T("Segoe UI")
                  : i == 2 ? _T("Missing Furigana Font")
                           : _T("Yu Gothic"));
        SetTextColor(dc, i == 1 ? RGB(225, 65, 60) : i == 2 ? RGB(130, 130, 130) : RGB(30, 70, 120));
        HFONT font = CreateFontIndirect(&settings.font);
        HGDIOBJ old_font = SelectObject(dc, font);
        const auto& layout = get_gdi_ruby_layout(dc, line, settings, cache, ruby_font, ruby_spec);
        if(!layout)
            success = false;
        else
        {
            TEXTMETRIC metrics = {};
            GetTextMetrics(dc, &metrics);
            const int top = 8 + i * 320;
            success &= draw_gdi_ruby(dc,
                                     CRect(20, top, 20 + int(settings.width), top + 300),
                                     *layout,
                                     ruby_font,
                                     top + metrics.tmAscent,
                                     settings.alignment);
            success &= layout->first_ruby_band > 0 && layout->height > float(metrics.tmHeight);
        }
        SelectObject(dc, old_font);
        DeleteObject(font);
    }
    GdiFlush();
    size_t colored = 0;
    const auto* pixels = static_cast<const uint8_t*>(memory);
    for(size_t i = 0; i < width * height * 4; i += 4)
        colored += pixels[i] != 255;
    success &= colored > 1000;
    success &= save_ruby_test_bitmap(_T("furigana-gdi.bmp"), width, height, width * 4, pixels);
    SelectObject(dc, old_bitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    ASSERT(success);
}
#endif

void LyricPanel::StopTimer()
{
    if(!m_timerRunning) return;
    m_timerRunning = false;

    KillTimer(m_panel_update_timer);
}

// (Attempt to) Compute the current playback time and duration for the currently-playing track.
// This should be trivial for everything playing from a local file, but for remote files (namely
// internet radio streams), we can't do the naive computation.
// In particular the playback control interface does not appear to return a valid track length
// (admittedly neither does the track info, but I'm leaving it in here in case that changes
// or is true some of the time) and playback position does not get reset when a new track
// starts playing on the radio stream.
LyricPanel::PlaybackTimeInfo LyricPanel::get_playback_time()
{
    service_ptr_t<playback_control> playback = playback_control::get();

    PlaybackTimeInfo result = {};
    result.current_time = playback->playback_get_position() - current_lyrics::model()->snapshot().radio_baseline;
    result.track_length = playback->playback_get_length_ex();
    if(result.track_length <= 0.0)
    {
        result.track_length = m_now_playing_info.info->info().get_length();
    }
    if(result.track_length <= 0.0)
    {
        result.track_length = -1.0; // We specifically want to avoid zero because we're likely to divide by this value
    }

    return result;
}

void announce_lyric_update(LyricUpdate lyric_update)
{
    fb2k::inMainThread2(
        [update = std::move(lyric_update)]() mutable
        {
            current_lyrics::publish(std::move(update));
        });
}

void apply_current_lyrics_to_panels()
{
    core_api::ensure_main_thread();
    const auto state = current_lyrics::model()->snapshot();
    for(auto* panel : g_active_panels) panel->apply_shared_lyrics(state);
}

void LyricPanel::apply_shared_lyrics(const lyrics_sharing::Snapshot& state)
{
    SearchAvoidanceReason avoided = SearchAvoidanceReason::Allowed;
    if(state.lyrics->reason == "no_display_demand") avoided = SearchAvoidanceReason::NoVisiblePanels;
    if(state.lyrics->reason == "instrumental") avoided = SearchAvoidanceReason::MarkedInstrumental;
    if(state.lyrics->reason == "skip_filter") avoided = SearchAvoidanceReason::MatchesSkipFilter;
    if(state.lyrics->reason == "repeated_failures") avoided = SearchAvoidanceReason::RepeatedFailures;
    if(!state.lyrics->data) m_force_japanese = false;
    set_source_lyrics(state.lyrics->data ? *state.lyrics->data : LyricData{});
    m_auto_search_avoided_reason = state.lyrics->status == "skipped" ? avoided : SearchAvoidanceReason::Allowed;
    m_auto_search_avoided_timestamp = filetimestamp_from_system_timer();
    Invalidate();
}

size_t num_visible_lyric_panels()
{
    core_api::ensure_main_thread(); // Required to avoid locking on g_active_panels

    size_t result = 0;
    for(LyricPanel* panel : g_active_panels)
    {
        assert(panel != nullptr);
        RECT r = {};
        const BOOL rect_success = GetWindowRect(panel->m_hWnd, &r);
        const bool rect_nonempty = rect_success && (r.left != r.right) && (r.top != r.bottom);
        const bool window_visible = IsWindowVisible(panel->m_hWnd);
        if(window_visible && rect_nonempty)
        {
            result++;
        }
    }
    return result;
}

void repaint_all_lyric_panels()
{
    fb2k::inMainThread2(
        []()
        {
            core_api::ensure_main_thread();
            for(LyricPanel* panel : g_active_panels)
            {
                assert(panel != nullptr);
                InvalidateRect(panel->m_hWnd, nullptr, TRUE);
            }
        });
}

void recompute_lyric_panel_backgrounds()
{
    fb2k::inMainThread2(
        []()
        {
            core_api::ensure_main_thread();
            for(LyricPanel* panel : g_active_panels)
            {
                assert(panel != nullptr);

                if(preferences::background::image_type() == BackgroundImageType::AlbumArt)
                {
                    now_playing_album_art_notify_manager::ptr art_manager = now_playing_album_art_notify_manager::get();
                    panel->on_album_art_retrieved(art_manager->current());
                }

                if(preferences::background::image_type() == BackgroundImageType::CustomImage)
                {
                    panel->load_custom_background_image();
                }
                panel->compute_background_image();
            }
        });
}
