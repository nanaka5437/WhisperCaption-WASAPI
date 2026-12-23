#include "SettingsDialog.h"
#include "PickerResource.h"
#include <Darkmodelib.h>

#include <commdlg.h>
#include <cderr.h>
#include <algorithm>
#include <array>
#include <string_view>

namespace {
constexpr int MaxPathLength = 32767;
constexpr int MaxArgsLength = 2048;
struct LanguageOption {
    const wchar_t* Label;
    const char* Code;
};
constexpr LanguageOption Languages[] = {
    {L"日本語", "ja"}, {L"英語", "en"}, {L"自動検出", "auto"}
};
// TranslationFormat in the dialog, in its order.
constexpr const wchar_t* FormatLabels[] = {L"汎用（指示文）", L"TranslateGemma", L"PLaMo 3 Translate"};
constexpr wchar_t ModelFilter[] = L"音声認識モデル (*.bin;*.gguf)\0*.bin;*.gguf\0すべてのファイル (*.*)\0*.*\0";

bool IsLocalFile(const std::wstring& value)
{
    const std::filesystem::path path(value);
    std::error_code error;
    return path.is_absolute() && std::filesystem::is_regular_file(path, error);
}

bool CleanValue(const std::wstring& value)
{
    return value.find_first_of(L"\r\n") == value.npos;
}

std::wstring Trim(const std::wstring& value)
{
    const auto start = value.find_first_not_of(L" \t");
    return start == value.npos ? std::wstring{} :
        value.substr(start, value.find_last_not_of(L" \t") - start + 1);
}

std::wstring StripOuterQuotes(std::wstring value)
{
    value = Trim(value);
    if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
        value = Trim(value.substr(1, value.size() - 2));
    return value;
}

bool HasInvalidPathChars(const std::wstring& value)
{
    return value.find_first_of(L"\"<>|*?\r\n") != value.npos;
}

std::wstring RelativeIfUnderBase(const std::filesystem::path& selected,
    const std::filesystem::path& baseDirectory)
{
    std::error_code selError;
    std::error_code baseError;
    const auto normSelected = std::filesystem::weakly_canonical(selected, selError);
    const auto normBase = std::filesystem::weakly_canonical(baseDirectory, baseError);
    const auto& sel = selError ? selected.lexically_normal() : normSelected;
    const auto& base = baseError ? baseDirectory.lexically_normal() : normBase;

    auto selIt = sel.begin();
    auto baseIt = base.begin();
    for (; baseIt != base.end(); ++baseIt) {
        if (baseIt->empty() || *baseIt == L".")
            continue;
        while (selIt != sel.end() && (selIt->empty() || *selIt == L"."))
            ++selIt;
        if (selIt == sel.end())
            return selected.wstring();
        const auto a = selIt->wstring();
        const auto b = baseIt->wstring();
        if (CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) != CSTR_EQUAL)
            return selected.wstring();
        ++selIt;
    }
    std::filesystem::path relative;
    for (; selIt != sel.end(); ++selIt)
        relative /= *selIt;
    if (!relative.empty() && *relative.begin() != L"..")
        return relative.wstring();
    return selected.wstring();
}

void SetDialogControlEnabled(HWND dialog, int controlId, bool enabled, int fallbackId)
{
    HWND control = GetDlgItem(dialog, controlId);
    if (!control)
        return;
    if (!enabled && GetFocus() == control) {
        HWND fallback = GetDlgItem(dialog, fallbackId);
        if (fallback && IsWindowEnabled(fallback))
            SendMessageW(dialog, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(fallback), TRUE);
    }
    EnableWindow(control, enabled);
}

struct SettingsDraft {
    HINSTANCE Instance;
    const std::filesystem::path& Path;
    AppSettings Settings;
    AudioApp Target;
    bool ProcessLoopback;
    std::vector<OutputDevice> Outputs;
};

void ShowSource(HWND window, const SettingsDraft& draft)
{
    const bool desktop = draft.Settings.Application.empty();
    SetDlgItemTextW(window, IDC_SETTINGS_SOURCE, AudioSourceLabel(draft.Settings, draft.Target).c_str());
    SetDialogControlEnabled(window, IDC_SETTINGS_OUTPUT, desktop, IDC_SETTINGS_CHOOSE_APP);
    SetDialogControlEnabled(window, IDC_SETTINGS_CHOOSE_APP, draft.ProcessLoopback, IDOK);
    SetDialogControlEnabled(window, IDC_SETTINGS_DESKTOP, !desktop,
        draft.ProcessLoopback ? IDC_SETTINGS_CHOOSE_APP : IDC_SETTINGS_OUTPUT);
}

void ReadDialog(HWND window, const SettingsDraft& draft, AppSettings& settings)
{
    const auto theme = SendDlgItemMessageW(window, IDC_SETTINGS_THEME, CB_GETCURSEL, 0, 0);
    if (theme != CB_ERR)
        settings.Theme = static_cast<AppTheme>(theme);
    settings.Model = Trim(ReadWindowText(GetDlgItem(window, IDC_SETTINGS_MODEL)));
    settings.Language = SelectedLanguage(GetDlgItem(window, IDC_SETTINGS_LANGUAGE));
    settings.Gpu = IsDlgButtonChecked(window, IDC_SETTINGS_GPU) == BST_CHECKED;
    settings.Output = SelectedOutput(GetDlgItem(window, IDC_SETTINGS_OUTPUT), draft.Outputs);
    auto& translation = settings.Translation;
    translation.Enabled = IsDlgButtonChecked(window, IDC_TRANSLATION_ENABLED) == BST_CHECKED;
    translation.Target = Trim(ReadWindowText(GetDlgItem(window, IDC_TRANSLATION_TARGET)));
    translation.Model = Trim(ReadWindowText(GetDlgItem(window, IDC_TRANSLATION_MODEL)));
    translation.Server = Trim(ReadWindowText(GetDlgItem(window, IDC_TRANSLATION_EXE)));
    translation.ServerModel = Trim(ReadWindowText(GetDlgItem(window, IDC_TRANSLATION_GGUF)));
    translation.ServerArgs = Trim(ReadWindowText(GetDlgItem(window, IDC_TRANSLATION_ARGS)));
    translation.Both = IsDlgButtonChecked(window, IDC_TRANSLATION_BOTH) == BST_CHECKED;
    const auto format = SendDlgItemMessageW(window, IDC_TRANSLATION_FORMAT, CB_GETCURSEL, 0, 0);
    if (format >= 0 && format < static_cast<LRESULT>(std::size(FormatLabels)))
        translation.Format = static_cast<TranslationFormat>(format);
    const auto port = Trim(ReadWindowText(GetDlgItem(window, IDC_TRANSLATION_PORT)));
    translation.Port = port.empty() || port.size() > 5 || port.find_first_not_of(L"0123456789") != port.npos
        ? 0 : std::stoi(port);
}

void FillDialog(HWND window, SettingsDraft& draft)
{
    const auto& settings = draft.Settings;
    for (const auto label : {L"Windows に合わせる", L"ライト", L"ダーク"})
        SendDlgItemMessageW(window, IDC_SETTINGS_THEME, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
    SendDlgItemMessageW(window, IDC_SETTINGS_THEME, CB_SETCURSEL, static_cast<WPARAM>(settings.Theme), 0);
    const auto& translation = settings.Translation;
    SetDlgItemTextW(window, IDC_SETTINGS_MODEL, settings.Model.c_str());
    HWND language = GetDlgItem(window, IDC_SETTINGS_LANGUAGE);
    FillLanguageSelection(language);
    SelectLanguage(language, settings.Language);
    RefreshOutputSelection(GetDlgItem(window, IDC_SETTINGS_OUTPUT), draft.Outputs, settings.Output);
    ShowSource(window, draft);
    CheckDlgButton(window, IDC_SETTINGS_GPU, settings.Gpu ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(window, IDC_TRANSLATION_ENABLED, translation.Enabled ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemTextW(window, IDC_TRANSLATION_TARGET, translation.Target.c_str());
    SetDlgItemInt(window, IDC_TRANSLATION_PORT, translation.Port, FALSE);
    SetDlgItemTextW(window, IDC_TRANSLATION_MODEL, translation.Model.c_str());
    SetDlgItemTextW(window, IDC_TRANSLATION_EXE, translation.Server.c_str());
    SetDlgItemTextW(window, IDC_TRANSLATION_GGUF, translation.ServerModel.c_str());
    SetDlgItemTextW(window, IDC_TRANSLATION_ARGS, translation.ServerArgs.c_str());
    CheckDlgButton(window, IDC_TRANSLATION_BOTH, translation.Both ? BST_CHECKED : BST_UNCHECKED);
    for (const auto label : FormatLabels)
        SendDlgItemMessageW(window, IDC_TRANSLATION_FORMAT, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
    SendDlgItemMessageW(window, IDC_TRANSLATION_FORMAT, CB_SETCURSEL, static_cast<WPARAM>(translation.Format), 0);
    SendDlgItemMessageW(window, IDC_TRANSLATION_TARGET, EM_SETLIMITTEXT, 32, 0);
    SendDlgItemMessageW(window, IDC_TRANSLATION_PORT, EM_SETLIMITTEXT, 5, 0);
    SendDlgItemMessageW(window, IDC_TRANSLATION_MODEL, EM_SETLIMITTEXT, 128, 0);
    for (const auto id : {IDC_SETTINGS_MODEL, IDC_TRANSLATION_EXE, IDC_TRANSLATION_GGUF})
        SendDlgItemMessageW(window, id, EM_SETLIMITTEXT, MaxPathLength, 0);
    SendDlgItemMessageW(window, IDC_TRANSLATION_ARGS, EM_SETLIMITTEXT, MaxArgsLength, 0);
}

void Browse(HWND window, int id, const wchar_t* filter, const std::filesystem::path& baseDirectory)
{
    const auto path = ChooseExistingFile(window, ReadWindowText(GetDlgItem(window, id)), filter, baseDirectory);
    if (!path.empty())
        SetDlgItemTextW(window, id, path.c_str());
}

INT_PTR CALLBACK SettingsProc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    auto* draft = reinterpret_cast<SettingsDraft*>(GetWindowLongPtrW(window, DWLP_USER));
    try {
        if (msg == WM_INITDIALOG) {
            draft = reinterpret_cast<SettingsDraft*>(lp);
            SetWindowLongPtrW(window, DWLP_USER, reinterpret_cast<LONG_PTR>(draft));
            FillDialog(window, *draft);
            dmlib::setDarkWndNotifySafe(window);
            return TRUE;
        }
        if (msg != WM_COMMAND || !draft)
            return FALSE;
        switch (LOWORD(wp)) {
        case IDOK: {
            auto next = draft->Settings;
            ReadDialog(window, *draft, next);
            const wchar_t* error = nullptr;
            if (next.Translation.Enabled) {
                error = TranslationSettingsError(
                    next.ResolvedTranslation(draft->Path.parent_path()), true);
            } else {
                // When translation is disabled, do not block saving other settings on empty
                // translation fields; only reject line breaks/oversized values and preserve a valid port.
                if (!CleanValue(next.Translation.ServerArgs) || next.Translation.ServerArgs.size() > MaxArgsLength
                        || !CleanValue(next.Translation.Server) || !CleanValue(next.Translation.ServerModel))
                    error = L"起動引数またはサーバーのパスを確認してください。";
                if (next.Translation.Port < 1 || next.Translation.Port > 65535)
                    next.Translation.Port = (draft->Settings.Translation.Port >= 1
                        && draft->Settings.Translation.Port <= 65535)
                        ? draft->Settings.Translation.Port : TranslationSettings{}.Port;
            }
            if (!error && !SaveAppSettings(draft->Path, next))
                error = L"設定ファイルを保存できませんでした。";
            if (error) {
                SetDlgItemTextW(window, IDC_TRANSLATION_ERROR, error);
            } else {
                draft->Settings = std::move(next);
                EndDialog(window, IDOK);
            }
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(window, IDCANCEL);
            return TRUE;
        case IDC_SETTINGS_MODEL_BROWSE:
            Browse(window, IDC_SETTINGS_MODEL, ModelFilter, draft->Path.parent_path());
            return TRUE;
        case IDC_SETTINGS_CHOOSE_APP:
            if (draft->ProcessLoopback && PickAudioApp(window, draft->Instance, draft->Target)) {
                draft->Settings.Application = draft->Target.Path;
                draft->Settings.ApplicationTitle = draft->Target.Title;
                ShowSource(window, *draft);
            }
            return TRUE;
        case IDC_SETTINGS_DESKTOP:
            draft->Settings.Application.clear();
            draft->Settings.ApplicationTitle.clear();
            draft->Target = {};
            ShowSource(window, *draft);
            return TRUE;
        case IDC_TRANSLATION_EXE_BROWSE:
            Browse(window, IDC_TRANSLATION_EXE, L"実行ファイル (*.exe)\0*.exe\0", draft->Path.parent_path());
            return TRUE;
        case IDC_TRANSLATION_GGUF_BROWSE:
            Browse(window, IDC_TRANSLATION_GGUF, L"GGUF モデル (*.gguf)\0*.gguf\0", draft->Path.parent_path());
            return TRUE;
        }
    } catch (...) {
        EndDialog(window, -1);
        return TRUE;
    }
    return FALSE;
}
}

std::wstring ReadWindowText(HWND window)
{
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(window)) + 1, L'\0');
    text.resize(GetWindowTextW(window, text.data(), static_cast<int>(text.size())));
    return text;
}

std::wstring ChooseExistingFile(HWND owner, const std::wstring& value, const wchar_t* filter,
    const std::filesystem::path& baseDirectory)
{
    std::wstring filename(MaxPathLength + 1, L'\0');
    std::wstring initialDir = baseDirectory.wstring();

    const auto cleaned = StripOuterQuotes(value);
    if (!cleaned.empty() && !HasInvalidPathChars(cleaned)) {
        const auto resolved = ResolveAppPath(baseDirectory, cleaned);
        if (!resolved.empty()) {
            const std::filesystem::path candidate(resolved);
            std::error_code error;
            if (std::filesystem::is_regular_file(candidate, error)) {
                if (resolved.size() < filename.size())
                    std::copy(resolved.begin(), resolved.end(), filename.begin());
                if (candidate.has_parent_path())
                    initialDir = candidate.parent_path().wstring();
            } else if (std::filesystem::is_directory(candidate, error)) {
                initialDir = candidate.wstring();
            } else if (candidate.has_parent_path()
                    && std::filesystem::is_directory(candidate.parent_path(), error)) {
                initialDir = candidate.parent_path().wstring();
            }
        }
    }

    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = filter;
    dialog.lpstrFile = filename.data();
    dialog.nMaxFile = static_cast<DWORD>(filename.size());
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    dialog.lpstrInitialDir = initialDir.empty() ? nullptr : initialDir.c_str();
    if (!GetOpenFileNameW(&dialog)) {
        if (CommDlgExtendedError() != FNERR_INVALIDFILENAME || filename[0] == L'\0')
            return {};
        filename[0] = L'\0';
        dialog.lpstrInitialDir = baseDirectory.empty() ? nullptr : baseDirectory.c_str();
        if (!GetOpenFileNameW(&dialog))
            return {};
    }
    const std::filesystem::path selected(filename.c_str());
    return RelativeIfUnderBase(selected, baseDirectory);
}

void FillLanguageSelection(HWND combo)
{
    for (const auto& language : Languages)
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(language.Label));
}

void SelectLanguage(HWND combo, const std::string& language)
{
    const auto match = std::find_if(std::begin(Languages), std::end(Languages),
        [&](const auto& item) { return item.Code == language; });
    SendMessageW(combo, CB_SETCURSEL, match == std::end(Languages) ? 0 : match - std::begin(Languages), 0);
}

std::string SelectedLanguage(HWND combo)
{
    const auto index = static_cast<size_t>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
    return index < std::size(Languages) ? Languages[index].Code : Languages[0].Code;
}

void RefreshOutputSelection(HWND combo, std::vector<OutputDevice>& outputs, const std::wstring& selected)
{
    ListOutputs(outputs);
    if (!selected.empty()
            && std::none_of(outputs.begin(), outputs.end(), [&](const auto& device) { return device.Id == selected; }))
        outputs.push_back({selected, L"保存済みの出力デバイス（未接続）"});
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Windows の既定の出力"));
    size_t choice = 0;
    for (size_t i = 0; i < outputs.size(); ++i) {
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(outputs[i].Name.c_str()));
        if (outputs[i].Id == selected)
            choice = i + 1;
    }
    SendMessageW(combo, CB_SETCURSEL, choice, 0);
}

std::wstring SelectedOutput(HWND combo, const std::vector<OutputDevice>& outputs)
{
    const auto index = static_cast<size_t>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
    return index > 0 && index <= outputs.size() ? outputs[index - 1].Id : std::wstring{};
}

std::wstring AudioSourceLabel(const AppSettings& settings, const AudioApp& target)
{
    if (settings.Application.empty())
        return L"対象: デスクトップ全体";
    if (target.Process.Id)
        return L"対象: " + target.Name + L" (" + std::to_wstring(target.Process.Id) + L")";
    return L"保存済みの対象: " + std::filesystem::path(settings.Application).filename().wstring();
}

const wchar_t* TranslationSettingsError(const TranslationSettings& settings, bool requireFiles)
{
    constexpr std::wstring_view languageChars = L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_";
    if (settings.Port < 1 || settings.Port > 65535)
        return L"ポート番号は 1～65535 を指定してください。";
    if (settings.Target.empty() || settings.Target.size() > 32
            || settings.Target.find_first_not_of(languageChars) != settings.Target.npos)
        return L"翻訳先に ja などの言語コードを指定してください。";
    if (settings.Model.empty() || settings.Model.size() > 128 || !CleanValue(settings.Model)
            || settings.Model.find(L'"') != settings.Model.npos)
        return L"サーバーで使うモデル名を指定してください。";
    if (!settings.Server.empty() && requireFiles) {
        if (!CleanValue(settings.Server) || settings.Server.find(L'"') != settings.Server.npos
                || !IsLocalFile(settings.Server))
            return L"llama-server.exe が見つかりません。相対パスは本アプリの場所が基準です。";
        if (!CleanValue(settings.ServerModel) || settings.ServerModel.find(L'"') != settings.ServerModel.npos
                || !IsLocalFile(settings.ServerModel))
            return L"自動起動用の GGUF モデルが見つかりません。相対パスは EXE の場所が基準です。";
    }
    if (!CleanValue(settings.ServerArgs) || settings.ServerArgs.size() > MaxArgsLength
            || !CleanValue(settings.Server) || !CleanValue(settings.ServerModel))
        return L"起動引数またはサーバーのパスを確認してください。";
    bool inQuotes = false;
    size_t backslashes = 0;
    for (wchar_t c : settings.ServerArgs) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        if (c == L'"' && (backslashes % 2 == 0))
            inQuotes = !inQuotes;
        backslashes = 0;
    }
    if (inQuotes)
        return L"起動引数のダブルクォート (\") が閉じられていません。";
    return nullptr;
}

bool EditAppSettings(HWND owner, HINSTANCE instance, const std::filesystem::path& path,
    AppSettings& settings, AudioApp& target, bool processLoopback)
{
    SettingsDraft draft{instance, path, settings, target, processLoopback, {}};
    const INT_PTR result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_SETTINGS),
        owner, SettingsProc, reinterpret_cast<LPARAM>(&draft));
    if (result == -1)
        MessageBoxW(owner, L"設定を開けませんでした。", L"WhisperCaption WASAPI", MB_ICONERROR);
    if (result != IDOK)
        return false;
    settings = std::move(draft.Settings);
    target = std::move(draft.Target);
    return true;
}
