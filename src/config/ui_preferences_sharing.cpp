#include "stdafx.h"
#include "lyrics_http_server.h"
#include "lyrics_sharing.h"
#include "preferences.h"
#include "resource.h"
#pragma warning(push, 0)
#include "foobar2000/SDK/coreDarkMode.h"
#include "foobar2000/helpers/atl-misc.h"
#pragma warning(pop)

namespace
{
    const GUID page_guid = { 0x526f7004, 0xb133, 0x4cf0, { 0x90, 0x85, 0xa5, 0x62, 0x93, 0x89, 0x11, 0x1a } };
    const GUID enabled_guid = { 0x526f7005, 0xb133, 0x4cf0, { 0x90, 0x85, 0xa5, 0x62, 0x93, 0x89, 0x11, 0x1a } };
    const GUID port_guid = { 0x526f7006, 0xb133, 0x4cf0, { 0x90, 0x85, 0xa5, 0x62, 0x93, 0x89, 0x11, 0x1a } };
    const GUID origins_guid = { 0x526f7007, 0xb133, 0x4cf0, { 0x90, 0x85, 0xa5, 0x62, 0x93, 0x89, 0x11, 0x1a } };
    const GUID token_guid = { 0x526f7008, 0xb133, 0x4cf0, { 0x90, 0x85, 0xa5, 0x62, 0x93, 0x89, 0x11, 0x1a } };
    cfg_bool enabled(enabled_guid, false);
    cfg_int port(port_guid, 27636);
    cfg_string origins(origins_guid, ""), token(token_guid, "");
    bool copy(HWND window, const std::string& text)
    {
        const auto wide = to_tstring(text);
        const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
        const auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if(!memory) return false;
        auto* target = GlobalLock(memory);
        if(!target)
        {
            GlobalFree(memory);
            return false;
        }
        memcpy(target, wide.c_str(), bytes);
        GlobalUnlock(memory);
        if(!OpenClipboard(window))
        {
            GlobalFree(memory);
            return false;
        }
        EmptyClipboard();
        const bool success = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        CloseClipboard();
        if(!success) GlobalFree(memory);
        return success;
    }
}
lyrics_sharing::Settings lyrics_sharing::settings()
{
    core_api::ensure_main_thread();
    return { enabled.get_value(), port.get_value(), origins.get_ptr(), token.get_ptr() };
}
void lyrics_sharing::save_settings(const Settings& value)
{
    core_api::ensure_main_thread();
    enabled = value.enabled;
    port = value.port;
    origins = value.origins.c_str();
    token = value.token.c_str();
}

class PreferencesSharing : public CDialogImpl<PreferencesSharing>, public preferences_page_instance
{
public:
    enum
    {
        IDD = IDD_PREFERENCES_SHARING
    };
    explicit PreferencesSharing(preferences_page_callback::ptr callback)
        : m_callback(callback)
    {
    }
    t_uint32 get_state() override
    {
        const auto stored = lyrics_sharing::settings();
        const auto value = read();
        auto result = preferences_state::resettable | preferences_state::dark_mode_supported;
        if(stored.enabled != value.enabled || stored.port != value.port || stored.origins != value.origins)
            result |= preferences_state::changed;
        return result;
    }
    void apply() override
    {
        const auto value = read();
        if(value.port < 1024 || value.port > 65535 || !lyrics_sharing::parse_origins(value.origins))
        {
            m_validation_error = "Use a port from 1024 to 65535 and one complete HTTP/HTTPS origin per line.";
            update();
            return;
        }
        m_validation_error.clear();
        lyrics_sharing::save_settings(value);
        lyrics_sharing::apply_preferences();
        update();
        m_callback->on_state_changed();
    }
    void reset() override
    {
        CheckDlgButton(IDC_SHARING_ENABLED, BST_UNCHECKED);
        SetDlgItemInt(IDC_SHARING_PORT, 27636, false);
        SetDlgItemText(IDC_SHARING_ORIGINS, _T(""));
        m_callback->on_state_changed();
    }
    BEGIN_MSG_MAP_EX(PreferencesSharing)
    MSG_WM_INITDIALOG(OnInitDialog)
    MSG_WM_TIMER(OnTimer)
    COMMAND_HANDLER_EX(IDC_SHARING_ENABLED, BN_CLICKED, OnChange)
    COMMAND_HANDLER_EX(IDC_SHARING_PORT, EN_CHANGE, OnChange)
    COMMAND_HANDLER_EX(IDC_SHARING_ORIGINS, EN_CHANGE, OnChange)
    COMMAND_HANDLER_EX(IDC_SHARING_COPY_API, BN_CLICKED, OnCopyApi)
    COMMAND_HANDLER_EX(IDC_SHARING_COPY_TOKEN, BN_CLICKED, OnCopyToken)
    COMMAND_HANDLER_EX(IDC_SHARING_REGENERATE, BN_CLICKED, OnRegenerate)
    COMMAND_HANDLER_EX(IDC_SHARING_OPEN_DEMO, BN_CLICKED, OnOpenDemo)
    COMMAND_HANDLER_EX(IDC_SHARING_COPY_DEMO, BN_CLICKED, OnCopyDemo)
    END_MSG_MAP()
private:
    lyrics_sharing::Settings read()
    {
        auto value = lyrics_sharing::settings();
        value.enabled = IsDlgButtonChecked(IDC_SHARING_ENABLED) == BST_CHECKED;
        BOOL translated = FALSE;
        value.port = int(GetDlgItemInt(IDC_SHARING_PORT, &translated, false));
        if(!translated) value.port = 0;
        const auto edit = GetDlgItem(IDC_SHARING_ORIGINS);
        std::tstring text(size_t(edit.GetWindowTextLength()) + 1, 0);
        edit.GetWindowText(text.data(), int(text.size()));
        text.resize(wcslen(text.c_str()));
        value.origins = from_tstring(text);
        return value;
    }
    std::string base()
    {
        return "http://127.0.0.1:" + std::to_string(lyrics_sharing::settings().port);
    }
    std::string demo()
    {
        return base() + "/overlay#token=" + lyrics_sharing::settings().token;
    }
    BOOL OnInitDialog(CWindow, LPARAM)
    {
        m_dark.AddDialogWithControls(m_hWnd);
        const auto stored = lyrics_sharing::settings();
        CheckDlgButton(IDC_SHARING_ENABLED, stored.enabled ? BST_CHECKED : BST_UNCHECKED);
        SetDlgItemInt(IDC_SHARING_PORT, stored.port, false);
        SetDlgItemText(IDC_SHARING_ORIGINS, to_tstring(stored.origins).c_str());
        SetTimer(1, 250);
        update();
        return FALSE;
    }
    void OnTimer(UINT_PTR)
    {
        update();
    }
    void OnChange(UINT, int, CWindow)
    {
        m_validation_error.clear();
        m_callback->on_state_changed();
    }
    void OnCopyApi(UINT, int, CWindow)
    {
        copy(m_hWnd, base());
    }
    void OnCopyToken(UINT, int, CWindow)
    {
        copy(m_hWnd, lyrics_sharing::settings().token);
    }
    void OnRegenerate(UINT, int, CWindow)
    {
        auto value = lyrics_sharing::settings();
        const auto credential = lyrics_sharing::new_token();
        if(credential.empty())
        {
            m_validation_error = "Could not generate a credential.";
            update();
            return;
        }
        m_validation_error.clear();
        value.token = credential;
        lyrics_sharing::save_settings(value);
        lyrics_sharing::apply_preferences();
        update();
    }
    void OnCopyDemo(UINT, int, CWindow)
    {
        copy(m_hWnd, demo());
    }
    void OnOpenDemo(UINT, int, CWindow)
    {
        if(!lyrics_sharing::settings().enabled)
        {
            m_validation_error = "Enable sharing and apply the preferences first.";
            update();
            return;
        }
        ShellExecuteW(m_hWnd, L"open", to_tstring(demo()).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    void update()
    {
        const auto status = lyrics_sharing::status();
        std::string text = status.state + "; " + std::to_string(status.clients) + " connected displays";
        if(!m_validation_error.empty()) text += "\r\n" + m_validation_error;
        else if(!status.error.empty()) text += "\r\n" + status.error;
        SetDlgItemText(IDC_SHARING_STATUS, to_tstring(text).c_str());
    }
    preferences_page_callback::ptr m_callback;
    std::string m_validation_error;
    fb2k::CCoreDarkModeHooks m_dark;
};
class PreferencesSharingImpl : public preferences_page_impl<PreferencesSharing>
{
public:
    const char* get_name() override
    {
        return "Sharing";
    }
    GUID get_guid() override
    {
        return page_guid;
    }
    GUID get_parent_guid() override
    {
        return GUID_PREFERENCES_PAGE_ROOT;
    }
};
static preferences_page_factory_t<PreferencesSharingImpl> sharing_preferences;
