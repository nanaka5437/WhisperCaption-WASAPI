#include <windows.h>
#include <Darkmodelib.h>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#include <objbase.h>
#include <algorithm>
#include <cwchar>
#include <deque>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>
#include "AppPicker.h"
#include "CaptionLog.h"
#include "CaptionTiming.h"
#include "Loopback.h"
#include "PickerResource.h"
#include "Recognizer.h"
#include "SettingsDialog.h"

namespace {
constexpr wchar_t Name[] = L"WhisperCaption WASAPI";
constexpr wchar_t OverlayClass[] = L"WhisperCaptionWASAPI.Overlay";
constexpr COLORREF Transparent = RGB(255, 0, 255);
constexpr ULONGLONG NoticeTimeout = 5000;
constexpr UINT_PTR CaptionTimer = 1;
constexpr ULONGLONG CaptionTimeout = 4500;
constexpr int CaptionMinimum = 1800; // How long a caption stays when more are waiting
constexpr UINT TextFormat = DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL;
enum Control : WORD {
    Model = 101, Browse, Output, Refresh, Language, Gpu, StartStop, Status,
    ChooseApp, DesktopAudio, Source, TranslateCaptions, SettingsOptions, OpenLog
};

std::filesystem::path ExecutablePath()
{
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length == path.size())
        throw std::runtime_error("Cannot determine the executable path");
    path.resize(length);
    return path;
}

void ConfigureTheme(AppTheme theme)
{
    HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW), 0, nullptr};
    const bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0)
        && (contrast.dwFlags & HCF_HIGHCONTRASTON);
    const bool dark = theme == AppTheme::Dark || (theme == AppTheme::System && dmlib::isDarkModeReg());
    const auto mode = highContrast ? dmlib::DarkModeType::classic :
        dark ? dmlib::DarkModeType::dark : dmlib::DarkModeType::light;
    dmlib::setDarkModeConfigEx(static_cast<UINT>(mode));
    dmlib::setDefaultColors(true);
}

void RefreshTheme(HWND main, AppTheme theme, HWND log)
{
    ConfigureTheme(theme);
    if (log) {
        dmlib::setDarkTitleBarEx(log, true);
        dmlib::setChildCtrlsTheme(log);
        RedrawWindow(log, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
    }
    for (HWND window = GetLastActivePopup(main); window; window = GetWindow(window, GW_OWNER)) {
        if (window == main || GetDlgItem(window, IDC_SETTINGS_THEME) || GetDlgItem(window, IDC_AUDIO_APP_LIST)) {
            dmlib::setDarkTitleBarEx(window, true);
            dmlib::setChildCtrlsTheme(window);
            RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
        }
        if (window == main)
            break;
    }
}

// Caption log system menu item that brings back a hidden main window.
// System menu commands must be below 0xF000 with the low four bits clear.
constexpr UINT ShowMainCommand = 0x0010;

int Scale(int size)
{
    return MulDiv(size, GetDpiForSystem(), 96);
}

// Temporarily disables a sibling top-level window while a modal dialog runs on another owner.
class ModalSiblingGuard {
public:
    explicit ModalSiblingGuard(HWND sibling)
        : m_sibling(sibling), m_wasEnabled(sibling && IsWindowEnabled(sibling))
    {
        if (m_wasEnabled)
            EnableWindow(m_sibling, FALSE);
    }
    ~ModalSiblingGuard()
    {
        if (m_wasEnabled && IsWindow(m_sibling))
            EnableWindow(m_sibling, TRUE);
    }
    ModalSiblingGuard(const ModalSiblingGuard&) = delete;
    ModalSiblingGuard& operator=(const ModalSiblingGuard&) = delete;

private:
    HWND m_sibling;
    bool m_wasEnabled;
};

void SetControlEnabled(HWND parent, int controlId, bool enabled, int fallbackFocusId)
{
    HWND control = GetDlgItem(parent, controlId);
    if (!control)
        return;
    if (!enabled && GetFocus() == control) {
        if (HWND fallback = GetDlgItem(parent, fallbackFocusId); fallback && IsWindowEnabled(fallback))
            SetFocus(fallback);
    }
    EnableWindow(control, enabled);
}

class App {
public:
    explicit App(HINSTANCE instance) : m_instance(instance) {}
    ~App() { Shutdown(); }
    bool Open();

private:
    static LRESULT CALLBACK MainProc(HWND window, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK OverlayProc(HWND window, UINT msg, WPARAM wp, LPARAM lp);
    bool CreateControls();
    HWND Add(const wchar_t* type, const wchar_t* text, DWORD style,
        int x, int y, int width, int height, WORD id = 0, DWORD ex = 0);
    void RefreshOutputs();
    void PickModel();
    void EditSettings();
    void ReadMainSettings();
    void ApplyMainSettings();
    void SetTranslationEnabled(bool enabled, HWND owner);
    void SetStatus(const std::wstring& text);
    void SaveSettings();
    void UpdateSourceControls();
    void Begin();
    void End(const wchar_t* status);
    void Shutdown();
    void Tick();
    void ShowLog();
    void CloseLog();
    void ApplyLogTopmost();
    void UpdateLog();
    void ClearLog();
    void FlushLogHistory();
    bool PollTranscript();
    static INT_PTR CALLBACK LogProc(HWND, UINT, WPARAM, LPARAM);
    HWND m_log = nullptr;
    bool m_paused = false;
    bool m_showOverlay = true;
    std::vector<Transcript::Cue> m_history;
    std::vector<Transcript::Cue> m_deferredLogCues;
    std::deque<size_t> m_displayedLengths;
    std::wstring m_statusText;
    void SetCaption(std::wstring caption);
    void ResetCaption();
    void PlaceOverlay();
    int CaptionHeight(int width) const;
    void PaintOverlay();

    HINSTANCE m_instance;
    HWND m_window = nullptr;
    HWND m_overlay = nullptr;
    HFONT m_captionFont = nullptr;
    Recognizer m_recognizer;
    Loopback m_loopback;
    std::vector<OutputDevice> m_outputs;
    AudioApp m_target;
    AppSettings m_settings;
    std::filesystem::path m_settingsPath;
    Transcript m_transcript;
    std::wstring m_caption;
    bool m_created = false;
    bool m_running = false;
    // The capture has been connected once in this run, and is now reopening the device.
    bool m_captureConnected = false;
    bool m_reconnecting = false;
    ULONGLONG m_noticeExpires = 0; // Until then Tick() leaves the status alone
    const bool m_processLoopback = SupportsProcessLoopback();
    ULONGLONG m_lastExpires = 0;
    ULONGLONG m_partialExpires = 0;
    std::vector<std::wstring> m_captions; // For the overlay, those not shown yet from m_display.Next
    CaptionTiming::Display m_display;
    std::wstring m_shown;                 // The committed caption on the overlay until m_lastExpires
};

bool App::Open()
{
    WNDCLASSEXW window{};
    window.cbSize = sizeof(window);
    window.hInstance = m_instance;
    window.lpfnWndProc = MainProc;
    window.lpszClassName = Name;
    window.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window.hIcon = LoadIconW(m_instance, MAKEINTRESOURCEW(IDI_CAPTION_APP));
    window.hIconSm = static_cast<HICON>(LoadImageW(m_instance, MAKEINTRESOURCEW(IDI_CAPTION_APP),
        IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    window.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    if (!window.hIcon || !window.hIconSm || !RegisterClassExW(&window))
        return false;
    window.style = CS_HREDRAW | CS_VREDRAW;
    window.lpfnWndProc = OverlayProc;
    window.lpszClassName = OverlayClass;
    window.hbrBackground = nullptr;
    window.hIcon = nullptr;
    window.hIconSm = nullptr;
    if (!RegisterClassExW(&window))
        return false;

    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT size{0, 0, Scale(540), Scale(312)};
    AdjustWindowRectEx(&size, style, FALSE, 0);
    return CreateWindowExW(0, Name, Name, style | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
        size.right - size.left, size.bottom - size.top, nullptr, nullptr, m_instance, this) != nullptr;
}

HWND App::Add(const wchar_t* type, const wchar_t* text, DWORD style,
    int x, int y, int width, int height, WORD id, DWORD ex)
{
    HWND control = CreateWindowExW(ex, type, text, WS_CHILD | WS_VISIBLE | style,
        Scale(x), Scale(y), Scale(width), Scale(height), m_window,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), m_instance, nullptr);
    if (!control)
        throw std::runtime_error("Cannot create the controls");
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    return control;
}

bool App::CreateControls()
{
    Add(L"STATIC", L"音声認識モデル（Whisper / Parakeet）", 0, 16, 14, 330, 18);
    m_settingsPath = ExecutablePath();
    m_settingsPath.replace_extension(L".ini");
    const auto defaultModel = m_settingsPath.parent_path() / L"ggml-base.bin";
    std::error_code fileError;
    const std::wstring modelPath = std::filesystem::is_regular_file(defaultModel, fileError)
        ? defaultModel.filename().wstring() : std::wstring{};
    m_settings = LoadAppSettings(m_settingsPath, modelPath);
    dmlib::initDarkMode();
    ConfigureTheme(m_settings.Theme);
    if (GetFileAttributesW(m_settingsPath.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND)
        SaveAppSettings(m_settingsPath, m_settings);
    if (m_processLoopback && !m_settings.Application.empty())
        m_target = FindAudioApp(m_settings.Application, m_settings.ApplicationTitle);
    Add(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP,
        16, 34, 411, 26, Model, WS_EX_CLIENTEDGE);
    Add(L"BUTTON", L"参照…", WS_TABSTOP, 437, 34, 87, 26, Browse);
    Add(L"STATIC", L"音声出力デバイス（デスクトップ全体）", 0, 16, 72, 330, 19);
    Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
        16, 92, 411, 220, Output);
    Add(L"BUTTON", L"更新", WS_TABSTOP, 437, 92, 87, 26, Refresh);
    Add(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS, 16, 136, 274, 19, Source);
    Add(L"BUTTON", L"ソフトを選択…", WS_TABSTOP, 294, 131, 133, 26, ChooseApp);
    Add(L"BUTTON", L"全体に戻す", WS_TABSTOP, 437, 131, 87, 26, DesktopAudio);
    Add(L"STATIC", L"認識言語", 0, 16, 180, 75, 21);
    HWND language = Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP,
        91, 176, 143, 130, Language);
    FillLanguageSelection(language);
    Add(L"BUTTON", L"GPU を使う", BS_AUTOCHECKBOX | WS_TABSTOP, 252, 176, 115, 26, Gpu);
    Add(L"BUTTON", L"開始", BS_DEFPUSHBUTTON | WS_TABSTOP, 437, 176, 87, 28, StartStop);
    Add(L"BUTTON", L"字幕を翻訳", BS_AUTOCHECKBOX | WS_TABSTOP, 16, 218, 130, 26, TranslateCaptions);
    Add(L"BUTTON", L"設定…", WS_TABSTOP, 154, 218, 110, 26, SettingsOptions);
    Add(L"BUTTON", L"字幕ログ…", WS_TABSTOP, 276, 218, 110, 26, OpenLog);
    Add(L"STATIC", L"音声認識モデルを選んで開始してください。", SS_LEFT,
        16, 262, 508, 38, Status);
    m_statusText = L"音声認識モデルを選んで開始してください。";
    ApplyMainSettings();

    dmlib::setWindowEraseBgSubclass(m_window);
    dmlib::setDarkWndNotifySafe(m_window);
    m_captionFont = CreateFontW(-Scale(32), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Yu Gothic UI");
    m_overlay = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
        WS_EX_NOACTIVATE | WS_EX_TOPMOST, OverlayClass, L"ライブ字幕", WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, m_instance, this);
    return m_captionFont && m_overlay
        && SetLayeredWindowAttributes(m_overlay, Transparent, 255, LWA_COLORKEY)
        && SetTimer(m_window, CaptionTimer, 100, nullptr);
}

void App::UpdateSourceControls()
{
    const bool desktop = m_settings.Application.empty();
    const auto text = AudioSourceLabel(m_settings, m_target);
    SetDlgItemTextW(m_window, Source, text.c_str());
    SetControlEnabled(m_window, ChooseApp, !m_running && m_processLoopback, StartStop);
    SetControlEnabled(m_window, DesktopAudio, !m_running && !desktop,
        m_processLoopback ? ChooseApp : StartStop);
    SetControlEnabled(m_window, Output, !m_running && desktop, StartStop);
    SetControlEnabled(m_window, Refresh, !m_running && desktop, StartStop);
}

void App::RefreshOutputs()
{
    RefreshOutputSelection(GetDlgItem(m_window, Output), m_outputs, m_settings.Output);
}

void App::PickModel()
{
    ModalSiblingGuard guard(m_log);
    const auto file = ChooseExistingFile(m_window, ReadWindowText(GetDlgItem(m_window, Model)),
        L"音声認識モデル (*.bin;*.gguf)\0*.bin;*.gguf\0すべてのファイル (*.*)\0*.*\0", m_settingsPath.parent_path());
    if (!file.empty()) {
        SetDlgItemTextW(m_window, Model, file.c_str());
        ReadMainSettings();
    }
}

void App::EditSettings()
{
    if (m_running)
        return;
    ModalSiblingGuard guard(m_log);
    if (EditAppSettings(m_window, m_instance, m_settingsPath, m_settings,
            m_target, m_processLoopback)) {
        ApplyMainSettings();
        RefreshTheme(m_window, m_settings.Theme, m_log);
        ApplyLogTopmost();
        UpdateLog();
    }
}

void App::ReadMainSettings()
{
    auto next = m_settings;
    next.Model = ReadWindowText(GetDlgItem(m_window, Model));
    next.Language = SelectedLanguage(GetDlgItem(m_window, Language));
    next.Gpu = IsDlgButtonChecked(m_window, Gpu) == BST_CHECKED;
    next.Output = SelectedOutput(GetDlgItem(m_window, Output), m_outputs);
    if (next != m_settings) {
        m_settings = std::move(next);
        SaveSettings();
    }
}

void App::ApplyMainSettings()
{
    SetDlgItemTextW(m_window, Model, m_settings.Model.c_str());
    SelectLanguage(GetDlgItem(m_window, Language), m_settings.Language);
    CheckDlgButton(m_window, Gpu, m_settings.Gpu ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(m_window, TranslateCaptions, m_settings.Translation.Enabled ? BST_CHECKED : BST_UNCHECKED);
    RefreshOutputs();
    UpdateSourceControls();
}

void App::SetStatus(const std::wstring& text)
{
    if (m_statusText == text)
        return;
    m_statusText = text;
    if (m_window)
        SetDlgItemTextW(m_window, Status, m_statusText.c_str());
    if (m_log)
        SetDlgItemTextW(m_log, IDC_LOG_STATUS, m_statusText.c_str());
}

void App::SaveSettings()
{
    if (!SaveAppSettings(m_settingsPath, m_settings)) {
        SetStatus(L"設定ファイルを保存できませんでした。");
        m_noticeExpires = GetTickCount64() + NoticeTimeout;
    }
}

void App::SetTranslationEnabled(bool enabled, HWND owner)
{
    if (enabled) {
        if (const auto* error = TranslationSettingsError(m_settings.ResolvedTranslation(m_settingsPath.parent_path()))) {
            CheckDlgButton(m_window, TranslateCaptions, BST_UNCHECKED);
            if (m_log)
                CheckDlgButton(m_log, IDC_LOG_TRANSLATE, BST_UNCHECKED);
            HWND dialogOwner = owner && IsWindowVisible(owner) ? owner : (IsWindowVisible(m_window) ? m_window : m_log);
            ModalSiblingGuard guard(dialogOwner == m_log ? m_window : m_log);
            MessageBoxW(dialogOwner, error, L"字幕の翻訳設定", MB_ICONWARNING);
            return;
        }
    }
    CheckDlgButton(m_window, TranslateCaptions, enabled ? BST_CHECKED : BST_UNCHECKED);
    if (m_log)
        CheckDlgButton(m_log, IDC_LOG_TRANSLATE, enabled ? BST_CHECKED : BST_UNCHECKED);
    if (enabled == m_settings.Translation.Enabled)
        return;
    m_settings.Translation.Enabled = enabled;
    if (m_running) {
        m_recognizer.SetTranslation(m_settings.ResolvedTranslation(m_settingsPath.parent_path()));
        ResetCaption();
    }
    SaveSettings();
}

void App::Begin()
{
    ReadMainSettings();
    RecognizerSettings settings;
    const auto directory = m_settingsPath.parent_path();
    settings.Model = ResolveAppPath(directory, m_settings.Model);
    settings.Translation = m_settings.ResolvedTranslation(directory);
    std::error_code error;
    if (!std::filesystem::is_regular_file(settings.Model, error)) {
        SetStatus(L"読み込む音声認識モデル (.bin / .gguf) を選んでください。");
        return;
    }
    settings.VadModel = ResolveAppPath(directory, m_settings.VadModel);
    if (m_settings.Translation.Enabled) {
        if (const auto* translationError = TranslationSettingsError(settings.Translation)) {
            SetStatus(translationError);
            return;
        }
    }
    settings.Directory = directory.wstring();
    settings.Language = m_settings.Language;
    settings.Gpu = m_settings.Gpu;
    if (!m_settings.Application.empty()) {
        if (!m_processLoopback) {
            SetStatus(L"この Windows ではソフト単位の音声を取得できません。");
            return;
        }
        if (!IsAudioAppRunning(m_target))
            m_target = FindAudioApp(m_settings.Application, m_settings.ApplicationTitle);
        if (!m_target.Process.Id) {
            SetStatus(L"保存済みのソフトを起動するか、一覧から対象を選び直してください。");
            return;
        }
    }
    m_recognizer.Start(settings);
    if (FAILED(m_loopback.Start(m_settings.Output, m_recognizer, m_target.Process))) {
        End(L"音声キャプチャを起動できませんでした。");
        return;
    }
    m_running = true;
    m_captureConnected = false;
    m_reconnecting = false;
    ClearLog();
    SetStatus(m_target.Process.Id ? L"選択したソフトに接続中…" : L"音声デバイスに接続中…");
    SetDlgItemTextW(m_window, StartStop, L"停止");
    for (const auto idToLock : {Model, Browse, Language, Gpu, SettingsOptions})
        SetControlEnabled(m_window, idToLock, false, StartStop);
    UpdateSourceControls();
    UpdateLog();
}

void App::End(const wchar_t* status)
{
    const bool wasRunning = m_running;
    const std::wstring finalStatus(status);
    m_running = false;
    m_paused = false;
    m_loopback.Stop();
    m_recognizer.Stop();
    if (wasRunning)
        PollTranscript();
    SetCaption({});
    SetDlgItemTextW(m_window, StartStop, L"開始");
    SetStatus(finalStatus);
    for (const auto id : {Model, Browse, Language, Gpu, SettingsOptions})
        EnableWindow(GetDlgItem(m_window, id), TRUE);
    UpdateSourceControls();
    UpdateLog();
}

void App::Shutdown()
{
    m_running = false;
    m_loopback.Stop();
    m_recognizer.Stop();
    if (m_overlay) {
        DestroyWindow(m_overlay);
        m_overlay = nullptr;
    }
    if (m_captionFont) {
        DeleteObject(m_captionFont);
        m_captionFont = nullptr;
    }
}

void App::ShowLog()
{
    if (!m_log) {
        // No owner: the log stays open, with its own taskbar button, while the
        // main window is minimized or closed to the background.
        m_log = CreateDialogParamW(m_instance, MAKEINTRESOURCEW(IDD_CAPTION_LOG), nullptr,
            LogProc, reinterpret_cast<LPARAM>(this));
        if (!m_log) {
            MessageBoxW(m_window, L"字幕ログを開けませんでした。", Name, MB_ICONERROR);
            return;
        }
        // Dialogs have no class icon; give the log window the application icon
        // for its title bar and Alt+Tab. LR_SHARED: no DestroyIcon needed.
        const auto loadIcon = [this](int width, int height) {
            return reinterpret_cast<LPARAM>(LoadImageW(m_instance, MAKEINTRESOURCEW(IDI_CAPTION_APP),
                IMAGE_ICON, width, height, LR_SHARED));
        };
        SendMessageW(m_log, WM_SETICON, ICON_SMALL,
            loadIcon(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON)));
        SendMessageW(m_log, WM_SETICON, ICON_BIG,
            loadIcon(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON)));
        if (const HMENU menu = GetSystemMenu(m_log, FALSE)) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, ShowMainCommand, L"メイン ウィンドウを表示");
        }
        m_displayedLengths.clear();
        m_deferredLogCues.clear();
        AppendHistory(GetDlgItem(m_log, IDC_LOG_HISTORY), m_history, m_displayedLengths);
        ApplyLogTopmost();
        UpdateLog();
    }
    ShowWindow(m_log, IsIconic(m_log) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(m_log);
}

void App::CloseLog()
{
    if (m_log)
        DestroyWindow(m_log);
    // The main window was closed while the log stayed open: quit now.
    if (m_window && !IsWindowVisible(m_window))
        DestroyWindow(m_window);
}

void App::ApplyLogTopmost()
{
    if (m_log)
        SetWindowPos(m_log, m_settings.LogTopmost ? HWND_TOPMOST : HWND_NOTOPMOST,
            0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void App::UpdateLog()
{
    if (!m_log)
        return;
    SetDlgItemTextW(m_log, IDC_LOG_STATUS, m_statusText.c_str());
    SetDlgItemTextW(m_log, IDC_LOG_PARTIAL, m_running ? m_transcript.Partial.c_str() : L"");
    CheckDlgButton(m_log, IDC_LOG_OVERLAY, m_showOverlay ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(m_log, IDC_LOG_TRANSLATE, m_settings.Translation.Enabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(m_log, IDC_LOG_TOPMOST, m_settings.LogTopmost ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemTextW(m_log, IDC_LOG_PAUSE, m_paused ? L"再開" : L"一時停止");
    EnableWindow(GetDlgItem(m_log, IDC_LOG_PAUSE), m_running);
    EnableWindow(GetDlgItem(m_log, IDC_LOG_SAVE), !m_history.empty());
    EnableWindow(GetDlgItem(m_log, IDC_LOG_CLEAR), m_running || !m_history.empty());
}

void App::ClearLog()
{
    m_history.clear();
    m_deferredLogCues.clear();
    m_displayedLengths.clear();
    m_transcript = {};
    ResetCaption();
    if (m_log)
        SetDlgItemTextW(m_log, IDC_LOG_HISTORY, L"");
    UpdateLog();
}

void App::FlushLogHistory()
{
    if (!m_log || m_deferredLogCues.empty())
        return;
    HWND edit = GetDlgItem(m_log, IDC_LOG_HISTORY);
    if (!edit || GetCapture() == edit)
        return;
    auto pending = std::move(m_deferredLogCues);
    m_deferredLogCues.clear();
    AppendHistory(edit, pending, m_displayedLengths);
}

bool App::PollTranscript()
{
    std::vector<Transcript::Cue> added;
    if (!m_recognizer.Poll(m_transcript, added))
        return false;
    if (m_log && !added.empty()) {
        HWND edit = GetDlgItem(m_log, IDC_LOG_HISTORY);
        if (edit && GetCapture() == edit) {
            m_deferredLogCues.insert(m_deferredLogCues.end(), added.begin(), added.end());
        } else {
            FlushLogHistory();
            if (edit)
                AppendHistory(edit, added, m_displayedLengths);
        }
    }
    for (auto& cue : added)
        m_history.push_back(std::move(cue));
    return true;
}

INT_PTR CALLBACK App::LogProc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, DWLP_USER));
    try {
        if (msg == WM_INITDIALOG) {
            SetWindowLongPtrW(window, DWLP_USER, lp);
            SendDlgItemMessageW(window, IDC_LOG_HISTORY, EM_SETLIMITTEXT, 0, 0);
            LayoutLog(window);
            dmlib::setDarkWndNotifySafe(window);
            return TRUE;
        }
        if (!app)
            return FALSE;
        switch (msg) {
        case WM_GETMINMAXINFO: {
            // Wide enough that the three check boxes do not meet the buttons.
            RECT bounds{0, 0, 370, 150};
            MapDialogRect(window, &bounds);
            AdjustWindowRectEx(&bounds,
                static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)), FALSE,
                static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE)));
            reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {
                bounds.right - bounds.left, bounds.bottom - bounds.top};
            return TRUE;
        }
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED)
                LayoutLog(window);
            return TRUE;
        case WM_CLOSE:
            app->CloseLog();
            return TRUE;
        case WM_SYSCOMMAND:
            if ((wp & 0xFFF0) != ShowMainCommand)
                return FALSE;
            ShowWindow(app->m_window, IsIconic(app->m_window) ? SW_RESTORE : SW_SHOW);
            SetForegroundWindow(app->m_window);
            return TRUE;
        case WM_NCDESTROY:
            app->m_log = nullptr;
            app->m_displayedLengths.clear();
            app->m_deferredLogCues.clear();
            return FALSE;
        case WM_COMMAND:
            if (HIWORD(wp) != BN_CLICKED)
                return FALSE;
            switch (LOWORD(wp)) {
            case IDCANCEL:
                app->CloseLog();
                return TRUE;
            case IDC_LOG_TOPMOST:
                app->m_settings.LogTopmost = IsDlgButtonChecked(window, IDC_LOG_TOPMOST) == BST_CHECKED;
                app->ApplyLogTopmost();
                app->SaveSettings();
                return TRUE;
            case IDC_LOG_OVERLAY:
                app->m_showOverlay = IsDlgButtonChecked(window, IDC_LOG_OVERLAY) == BST_CHECKED;
                if (!app->m_showOverlay)
                    app->SetCaption({});
                return TRUE;
            case IDC_LOG_TRANSLATE:
                app->SetTranslationEnabled(
                    IsDlgButtonChecked(window, IDC_LOG_TRANSLATE) == BST_CHECKED, window);
                app->UpdateLog();
                return TRUE;
            case IDC_LOG_PAUSE:
                if (app->m_running) {
                    app->m_paused = !app->m_paused;
                    app->m_recognizer.SetPaused(app->m_paused);
                    app->ResetCaption();
                    app->UpdateLog();
                }
                return TRUE;
            case IDC_LOG_CLEAR:
                if (app->m_running)
                    app->m_recognizer.Reset();
                app->ClearLog();
                return TRUE;
            case IDC_LOG_SAVE: {
                ModalSiblingGuard guard(app->m_window);
                if (!SaveTranscript(window, app->m_history))
                    MessageBoxW(window, L"字幕ログを保存できませんでした。", Name, MB_ICONERROR);
                return TRUE;
            }
            }
        }
    } catch (...) {
        MessageBoxW(window, L"字幕ログの処理中にエラーが発生しました。", Name, MB_ICONERROR);
        return TRUE;
    }
    return FALSE;
}

void App::Tick()
{
    FlushLogHistory();
    if (!m_running)
        return;
    const auto captureStatus = m_loopback.Status();
    if (FAILED(captureStatus)) {
        if (m_target.Process.Id && captureStatus == HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED)) {
            m_target = {};
            End(L"対象のソフトが終了しました。再起動してから開始してください。");
            return;
        }
        wchar_t message[110]{};
        const wchar_t* format = m_target.Process.Id
            ? L"ソフトの音声取得に失敗しました (0x%08lX)。対象を選び直してください。"
            : L"音声キャプチャを停止しました (0x%08lX)。出力を更新して再開してください。";
        swprintf_s(message, format,
            static_cast<unsigned long>(captureStatus));
        m_target = {};
        End(message);
        return;
    }
    // S_FALSE after the first connection: the capture thread lost the device
    // (removed, default output changed) and retries until it is back.
    if (captureStatus == S_OK) {
        m_captureConnected = true;
        if (m_reconnecting) {
            m_reconnecting = false;
            SetStatus(m_transcript.Status.empty() ? L"再接続しました。" : m_transcript.Status);
        }
    } else if (m_captureConnected && !m_reconnecting) {
        m_reconnecting = true;
        // SetStatus updates the caption log's status line too.
        SetStatus(m_target.Process.Id ? L"選択したソフトの音声に再接続中…" : L"音声デバイスに再接続中…");
    }
    const auto previousPartial = m_transcript.Partial;
    const auto now = GetTickCount64();
    if (PollTranscript()) {
        if (m_transcript.Failed) {
            End(m_transcript.Status.c_str());
            return;
        }
        if (captureStatus == S_OK && now >= m_noticeExpires)
            SetStatus(m_transcript.Status);
        UpdateLog();
        m_captions.insert(m_captions.end(), m_transcript.Captions.begin(), m_transcript.Captions.end());
        if (!m_settings.Translation.Enabled) {
            if (m_transcript.Partial.empty())
                m_partialExpires = 0;
            else if (previousPartial != m_transcript.Partial)
                m_partialExpires = now + CaptionTimeout;
        } else {
            m_partialExpires = 0;
        }
    } else if (captureStatus == S_OK && now >= m_noticeExpires && !m_transcript.Status.empty()) {
        SetStatus(m_transcript.Status);
    }
    // Captions committed together are shown one after another, unless they were
    // on the overlay as partial text before.
    const bool seen = !m_settings.Translation.Enabled && !previousPartial.empty();
    if (m_display.Advance(m_captions.size(), now, seen ? 0 : CaptionMinimum)) {
        m_shown = m_captions[m_display.Next - 1];
        m_lastExpires = now + CaptionTimeout;
        if (m_display.Next == m_captions.size()) {
            m_captions.clear();
            m_display.Next = 0;
        }
    }
    if (!m_showOverlay || m_paused) {
        SetCaption({});
    } else if (!m_settings.Translation.Enabled && !m_transcript.Partial.empty() && now < m_partialExpires) {
        SetCaption(m_transcript.Partial);
    } else if (now < m_lastExpires) {
        SetCaption(m_shown);
    } else {
        SetCaption({});
    }
}

// Hides the caption and drops those still to be shown.
void App::ResetCaption()
{
    m_captions.clear();
    m_display = {};
    m_shown.clear();
    m_lastExpires = 0;
    m_partialExpires = 0;
    SetCaption({});
}

void App::SetCaption(std::wstring caption)
{
    if (m_caption == caption)
        return;
    m_caption = std::move(caption);
    if (m_caption.empty()) {
        if (m_overlay)
            ShowWindow(m_overlay, SW_HIDE);
    } else {
        SetWindowTextW(m_overlay, m_caption.c_str());
        PlaceOverlay();
        InvalidateRect(m_overlay, nullptr, FALSE);
    }
}

// The height that PaintOverlay() needs for the whole caption.
int App::CaptionHeight(int width) const
{
    HDC dc = GetDC(m_overlay);
    if (!dc)
        return 0;
    const auto oldFont = SelectObject(dc, m_captionFont);
    RECT text{Scale(14), 0, width - Scale(14), 0};
    DrawTextW(dc, m_caption.c_str(), -1, &text, TextFormat | DT_CALCRECT);
    SelectObject(dc, oldFont);
    ReleaseDC(m_overlay, dc);
    return text.bottom + Scale(10) * 2;
}

void App::PlaceOverlay()
{
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    HMONITOR targetMonitor = nullptr;
    if (IsIconic(m_window)) {
        WINDOWPLACEMENT placement{sizeof(placement)};
        if (GetWindowPlacement(m_window, &placement))
            targetMonitor = MonitorFromRect(&placement.rcNormalPosition, MONITOR_DEFAULTTONEAREST);
    }
    if (!targetMonitor)
        targetMonitor = MonitorFromWindow(m_window, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(targetMonitor, &monitor))
        return;
    const auto& area = monitor.rcWork;
    const int width = std::min<int>(Scale(980), (area.right - area.left) * 9 / 10);
    // Taller for a long caption, whose last lines would be cut off.
    const int height = std::min<int>(std::max(CaptionHeight(width),
        Scale(m_settings.Translation.Enabled && m_settings.Translation.Both ? 216 : 152)),
        area.bottom - area.top - 2 * Scale(36));
    SetWindowPos(m_overlay, HWND_TOPMOST, area.left + (area.right - area.left - width) / 2,
        area.bottom - height - Scale(36), width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void App::PaintOverlay()
{
    PAINTSTRUCT paint{};
    HDC target = BeginPaint(m_overlay, &paint);
    RECT rect{};
    GetClientRect(m_overlay, &rect);
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bitmap = CreateCompatibleBitmap(target, rect.right, rect.bottom);
    if (dc && bitmap) {
        const auto oldBitmap = SelectObject(dc, bitmap);
        const auto oldFont = SelectObject(dc, m_captionFont);
        SetDCBrushColor(dc, Transparent);
        FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        RECT text{Scale(14), 0, rect.right - Scale(14), 0};
        DrawTextW(dc, m_caption.c_str(), -1, &text, TextFormat | DT_CALCRECT);
        const LONG padding = Scale(10);
        const LONG top = std::max<LONG>(0, rect.bottom - text.bottom - padding * 2);
        SetDCBrushColor(dc, RGB(24, 26, 30));
        const auto oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
        const auto oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
        RoundRect(dc, 0, top, rect.right, rect.bottom, Scale(14), Scale(14));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        text = {Scale(14), top + padding, rect.right - Scale(14), rect.bottom - padding};
        DrawTextW(dc, m_caption.c_str(), -1, &text, TextFormat);
        BitBlt(target, 0, 0, rect.right, rect.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldFont);
        SelectObject(dc, oldBitmap);
    }
    if (bitmap)
        DeleteObject(bitmap);
    if (dc)
        DeleteDC(dc);
    EndPaint(m_overlay, &paint);
}

LRESULT CALLBACK App::MainProc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        auto* app = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        app->m_window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!app)
        return DefWindowProcW(window, msg, wp, lp);
    try {
        switch (msg) {
        case WM_CREATE:
            if (!app->CreateControls())
                return -1;
            app->m_created = true;
            return 0;
        case WM_COMMAND:
            if ((HIWORD(wp) == EN_KILLFOCUS && LOWORD(wp) == Model)
                    || (HIWORD(wp) == CBN_SELCHANGE && (LOWORD(wp) == Language || LOWORD(wp) == Output))) {
                app->ReadMainSettings();
                return 0;
            }
            if (HIWORD(wp) != BN_CLICKED)
                break;
            switch (LOWORD(wp)) {
            case Browse: app->PickModel(); return 0;
            case Refresh: app->RefreshOutputs(); return 0;
            case TranslateCaptions:
                app->SetTranslationEnabled(
                    IsDlgButtonChecked(window, TranslateCaptions) == BST_CHECKED, window);
                app->UpdateLog();
                return 0;
            case OpenLog: app->ShowLog(); return 0;
            case SettingsOptions: app->EditSettings(); return 0;
            case Gpu: app->ReadMainSettings(); return 0;
            case ChooseApp:
                if (!app->m_running && app->m_processLoopback) {
                    ModalSiblingGuard guard(app->m_log);
                    if (PickAudioApp(window, app->m_instance, app->m_target)) {
                        app->m_settings.Application = app->m_target.Path;
                        app->m_settings.ApplicationTitle = app->m_target.Title;
                        app->UpdateSourceControls();
                        app->SaveSettings();
                    }
                }
                return 0;
            case DesktopAudio:
                if (!app->m_running) {
                    app->m_target = {};
                    app->m_settings.Application.clear();
                    app->m_settings.ApplicationTitle.clear();
                    app->UpdateSourceControls();
                    app->SaveSettings();
                }
                return 0;
            case StartStop:
                if (app->m_running)
                    app->End(L"停止中");
                else
                    app->Begin();
                return 0;
            }
            break;
        case WM_SETTINGCHANGE:
            if (wp == SPI_SETHIGHCONTRAST || (app->m_settings.Theme == AppTheme::System
                    && lp && wcscmp(reinterpret_cast<LPCWSTR>(lp), L"ImmersiveColorSet") == 0))
                RefreshTheme(window, app->m_settings.Theme, app->m_log);
            break;
        case WM_TIMER:
            if (wp == CaptionTimer)
                app->Tick();
            return 0;
        case WM_EXITSIZEMOVE:
        case WM_DISPLAYCHANGE:
            if (!app->m_caption.empty()) {
                app->PlaceOverlay();
                InvalidateRect(app->m_overlay, nullptr, FALSE);
            }
            return 0;
        case WM_CLOSE:
            app->ReadMainSettings();
            if (app->m_log) {
                // Keep running for the open caption log. Closing it quits.
                ShowWindow(window, SW_HIDE);
                return 0;
            }
            break;
        case WM_DESTROY:
            if (app->m_log)
                DestroyWindow(app->m_log);
            KillTimer(window, CaptionTimer);
            app->Shutdown();
            if (app->m_created)
                PostQuitMessage(0);
            return 0;
        case WM_NCDESTROY:
            app->m_window = nullptr;
            break;
        }
    } catch (...) {
        if (msg == WM_CREATE)
            return -1;
        app->End(L"エラーが発生しました。モデルと音声デバイスを確認してください。");
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

LRESULT CALLBACK App::OverlayProc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    if (msg == WM_PAINT) {
        auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (app)
            app->PaintOverlay();
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    SetProcessDPIAware();
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) {
        MessageBoxW(nullptr, L"Windows の COM を初期化できませんでした。", Name, MB_ICONERROR);
        return 1;
    }
    int result = 1;
    {
        App app(instance);
        if (app.Open()) {
            MSG message{};
            BOOL status;
            while ((status = GetMessageW(&message, nullptr, 0, 0)) > 0) {
                if (!IsDialogMessageW(message.hwnd ? GetAncestor(message.hwnd, GA_ROOT) : nullptr, &message)) {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            }
            if (status == 0)
                result = static_cast<int>(message.wParam);
        } else {
            MessageBoxW(nullptr, L"アプリのウィンドウを作成できませんでした。", Name, MB_ICONERROR);
        }
    }
    CoUninitialize();
    return result;
}
