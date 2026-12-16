#include <windows.h>
#include <Darkmodelib.h>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#include <objbase.h>
#include <algorithm>
#include <cwchar>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>
#include "AppPicker.h"
#include "Loopback.h"
#include "PickerResource.h"
#include "Recognizer.h"
#include "SettingsDialog.h"

namespace {
constexpr wchar_t Name[] = L"WhisperCaption WASAPI";
constexpr wchar_t OverlayClass[] = L"WhisperCaptionWASAPI.Overlay";
constexpr COLORREF Transparent = RGB(255, 0, 255);
constexpr UINT_PTR CaptionTimer = 1;
constexpr ULONGLONG CaptionTimeout = 4500;
constexpr UINT TextFormat = DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL;
enum Control : WORD {
    Model = 101, Browse, Output, Refresh, Language, Gpu, StartStop, Status,
    ChooseApp, DesktopAudio, Source, TranslateCaptions, SettingsOptions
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

void RefreshTheme(HWND main, AppTheme theme)
{
    ConfigureTheme(theme);
    // Only the main window and our two modal dialogs use this theme.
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

int Scale(int size)
{
    return MulDiv(size, GetDpiForSystem(), 96);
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
    void ToggleTranslation();
    void SaveSettings();
    void UpdateSourceControls();
    void Begin();
    void End(const wchar_t* status);
    void Shutdown();
    void Tick();
    void SetCaption(std::wstring caption);
    void PlaceOverlay();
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
    bool m_running = false;
    const bool m_processLoopback = SupportsProcessLoopback();
    ULONGLONG m_expires = 0;
    unsigned long long m_revision = 0;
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
    Add(L"STATIC", L"Whisper モデル", 0, 16, 14, 160, 18);
    m_settingsPath = ExecutablePath();
    m_settingsPath.replace_extension(L".ini");
    const auto defaultModel = m_settingsPath.parent_path() / L"ggml-base.bin";
    const std::wstring modelPath = std::filesystem::is_regular_file(defaultModel)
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
    Add(L"STATIC", L"", SS_ENDELLIPSIS, 16, 136, 274, 19, Source);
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
    Add(L"STATIC", L"Whisper モデルを選んで開始してください。", SS_LEFT,
        16, 262, 508, 38, Status);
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
    EnableWindow(GetDlgItem(m_window, ChooseApp), !m_running && m_processLoopback);
    EnableWindow(GetDlgItem(m_window, DesktopAudio), !m_running && !desktop);
    EnableWindow(GetDlgItem(m_window, Output), !m_running && desktop);
    EnableWindow(GetDlgItem(m_window, Refresh), !m_running && desktop);
}

void App::RefreshOutputs()
{
    RefreshOutputSelection(GetDlgItem(m_window, Output), m_outputs, m_settings.Output);
}

void App::PickModel()
{
    const auto file = ChooseExistingFile(m_window, ReadWindowText(GetDlgItem(m_window, Model)),
        L"Whisper モデル (*.bin)\0*.bin\0すべてのファイル (*.*)\0*.*\0", m_settingsPath.parent_path());
    if (!file.empty()) {
        SetDlgItemTextW(m_window, Model, file.c_str());
        ReadMainSettings();
    }
}

void App::EditSettings()
{
    if (!m_running && EditAppSettings(m_window, m_instance, m_settingsPath, m_settings,
            m_target, m_processLoopback)) {
        ApplyMainSettings();
        RefreshTheme(m_window, m_settings.Theme);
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

void App::SaveSettings()
{
    if (!SaveAppSettings(m_settingsPath, m_settings))
        SetDlgItemTextW(m_window, Status, L"設定ファイルを保存できませんでした。");
}

void App::ToggleTranslation()
{
    const bool enabled = IsDlgButtonChecked(m_window, TranslateCaptions) == BST_CHECKED;
    if (enabled) {
        if (const auto* error = TranslationSettingsError(m_settings.ResolvedTranslation(m_settingsPath.parent_path()))) {
            CheckDlgButton(m_window, TranslateCaptions, BST_UNCHECKED);
            MessageBoxW(m_window, error, L"字幕の翻訳設定", MB_ICONWARNING);
            return;
        }
    }
    if (enabled == m_settings.Translation.Enabled)
        return;
    m_settings.Translation.Enabled = enabled;
    if (m_running) {
        m_recognizer.SetTranslation(m_settings.ResolvedTranslation(m_settingsPath.parent_path()));
        m_expires = 0;
        SetCaption({});
    }
    SaveSettings();
}

void App::Begin()
{
    ReadMainSettings();
    RecognizerSettings settings;
    const auto directory = m_settingsPath.parent_path();
    settings.Model = ResolveModelPath(directory, m_settings.Model);
    settings.Translation = m_settings.ResolvedTranslation(directory);
    std::error_code error;
    if (!std::filesystem::is_regular_file(settings.Model, error)) {
        SetDlgItemTextW(m_window, Status, L"読み込む Whisper モデル (.bin) を選んでください。");
        return;
    }
    if (m_settings.Translation.Enabled) {
        if (const auto* translationError = TranslationSettingsError(settings.Translation)) {
            SetDlgItemTextW(m_window, Status, translationError);
            return;
        }
    }
    settings.Directory = directory.wstring();
    settings.Language = m_settings.Language;
    settings.Gpu = m_settings.Gpu;
    if (!m_settings.Application.empty()) {
        if (!m_processLoopback) {
            SetDlgItemTextW(m_window, Status, L"この Windows ではソフト単位の音声を取得できません。");
            return;
        }
        if (!IsAudioAppRunning(m_target))
            m_target = FindAudioApp(m_settings.Application, m_settings.ApplicationTitle);
        if (!m_target.Process.Id) {
            SetDlgItemTextW(m_window, Status, L"保存済みのソフトを起動するか、一覧から対象を選び直してください。");
            return;
        }
    }
    m_transcript = {};
    m_revision = 0;
    m_expires = 0;
    m_recognizer.Start(settings);
    if (FAILED(m_loopback.Start(m_settings.Output, m_recognizer, m_target.Process))) {
        End(L"音声キャプチャを起動できませんでした。");
        return;
    }
    m_running = true;
    SetDlgItemTextW(m_window, Status, m_target.Process.Id ? L"選択したソフトに接続中…" : L"音声デバイスに接続中…");
    SetDlgItemTextW(m_window, StartStop, L"停止");
    for (const auto idToLock : {Model, Browse, Language, Gpu, SettingsOptions})
        EnableWindow(GetDlgItem(m_window, idToLock), FALSE);
    UpdateSourceControls();
}

void App::End(const wchar_t* status)
{
    m_running = false;
    m_loopback.Stop();
    m_recognizer.Stop();
    SetCaption({});
    SetDlgItemTextW(m_window, StartStop, L"開始");
    SetDlgItemTextW(m_window, Status, status);
    for (const auto id : {Model, Browse, Language, Gpu, SettingsOptions})
        EnableWindow(GetDlgItem(m_window, id), TRUE);
    UpdateSourceControls();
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

void App::Tick()
{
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
    const auto previousPartial = m_transcript.Partial;
    const auto now = GetTickCount64();
    if (m_recognizer.Poll(m_transcript)) {
        if (m_transcript.Failed) {
            End(m_transcript.Status.c_str());
            return;
        }
        if (captureStatus == S_OK)
            SetDlgItemTextW(m_window, Status, m_transcript.Status.c_str());
        if (m_revision != m_transcript.Revision
                || (!m_settings.Translation.Enabled && previousPartial != m_transcript.Partial)) {
            m_revision = m_transcript.Revision;
            m_expires = now + CaptionTimeout;
        }
    } else if (captureStatus == S_OK && !m_transcript.Status.empty()) {
        SetDlgItemTextW(m_window, Status, m_transcript.Status.c_str());
    }
    if (now >= m_expires) {
        SetCaption({});
    } else {
        SetCaption(m_settings.Translation.Enabled || m_transcript.Partial.empty()
            ? m_transcript.Last : m_transcript.Partial);
    }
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

void App::PlaceOverlay()
{
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(m_window, MONITOR_DEFAULTTONEAREST), &monitor))
        return;
    const auto& area = monitor.rcWork;
    const int width = std::min<int>(Scale(980), (area.right - area.left) * 9 / 10);
    const int height = Scale(m_settings.Translation.Enabled && m_settings.Translation.Both ? 216 : 152);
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
            return app->CreateControls() ? 0 : -1;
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
            case TranslateCaptions: app->ToggleTranslation(); return 0;
            case SettingsOptions: app->EditSettings(); return 0;
            case Gpu: app->ReadMainSettings(); return 0;
            case ChooseApp:
                if (!app->m_running && app->m_processLoopback
                        && PickAudioApp(window, app->m_instance, app->m_target)) {
                    app->m_settings.Application = app->m_target.Path;
                    app->m_settings.ApplicationTitle = app->m_target.Title;
                    app->UpdateSourceControls();
                    app->SaveSettings();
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
                RefreshTheme(window, app->m_settings.Theme);
            break;
        case WM_TIMER:
            if (wp == CaptionTimer)
                app->Tick();
            return 0;
        case WM_EXITSIZEMOVE:
        case WM_DISPLAYCHANGE:
            if (!app->m_caption.empty())
                app->PlaceOverlay();
            return 0;
        case WM_CLOSE:
            app->ReadMainSettings();
            break;
        case WM_DESTROY:
            KillTimer(window, CaptionTimer);
            app->Shutdown();
            PostQuitMessage(0);
            return 0;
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
