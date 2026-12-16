#include "TranslationDialog.h"
#include "PickerResource.h"

#include <commdlg.h>
#include <algorithm>
#include <filesystem>
#include <string_view>

namespace {
constexpr wchar_t Section[] = L"Translation";
constexpr int MaxPathLength = 32767;
constexpr int MaxArgsLength = 2048;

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

std::wstring Trim(std::wstring value)
{
    const auto start = value.find_first_not_of(L" \t");
    if (start == value.npos)
        return {};
    return value.substr(start, value.find_last_not_of(L" \t") - start + 1);
}

bool ReadDialog(HWND window, TranslationSettings& settings)
{
    settings.Target = Trim(ReadWindowText(GetDlgItem(window, IDC_TRANSLATION_TARGET)));
    settings.Model = Trim(ReadWindowText(GetDlgItem(window, IDC_TRANSLATION_MODEL)));
    settings.Server = Trim(ReadWindowText(GetDlgItem(window, IDC_TRANSLATION_EXE)));
    settings.ServerModel = Trim(ReadWindowText(GetDlgItem(window, IDC_TRANSLATION_GGUF)));
    settings.ServerArgs = Trim(ReadWindowText(GetDlgItem(window, IDC_TRANSLATION_ARGS)));
    settings.Both = IsDlgButtonChecked(window, IDC_TRANSLATION_BOTH) == BST_CHECKED;
    settings.TranslateGemma = IsDlgButtonChecked(window, IDC_TRANSLATION_GEMMA) == BST_CHECKED;
    const auto port = ReadWindowText(GetDlgItem(window, IDC_TRANSLATION_PORT));
    settings.Port = port.empty() || port.size() > 5 || port.find_first_not_of(L"0123456789") != port.npos
        ? 0 : std::stoi(port);
    const auto* error = TranslationSettingsError(settings);
    SetDlgItemTextW(window, IDC_TRANSLATION_ERROR, error ? error : L"");
    return error == nullptr;
}

INT_PTR CALLBACK TranslationProc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    auto* settings = reinterpret_cast<TranslationSettings*>(GetWindowLongPtrW(window, DWLP_USER));
    try {
        if (msg == WM_INITDIALOG) {
            settings = reinterpret_cast<TranslationSettings*>(lp);
            SetWindowLongPtrW(window, DWLP_USER, reinterpret_cast<LONG_PTR>(settings));
            SetDlgItemTextW(window, IDC_TRANSLATION_TARGET, settings->Target.c_str());
            SetDlgItemInt(window, IDC_TRANSLATION_PORT, settings->Port, FALSE);
            SetDlgItemTextW(window, IDC_TRANSLATION_MODEL, settings->Model.c_str());
            SetDlgItemTextW(window, IDC_TRANSLATION_EXE, settings->Server.c_str());
            SetDlgItemTextW(window, IDC_TRANSLATION_GGUF, settings->ServerModel.c_str());
            SetDlgItemTextW(window, IDC_TRANSLATION_ARGS, settings->ServerArgs.c_str());
            CheckDlgButton(window, IDC_TRANSLATION_BOTH, settings->Both ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(window, IDC_TRANSLATION_GEMMA, settings->TranslateGemma ? BST_CHECKED : BST_UNCHECKED);
            SendDlgItemMessageW(window, IDC_TRANSLATION_TARGET, EM_SETLIMITTEXT, 32, 0);
            SendDlgItemMessageW(window, IDC_TRANSLATION_PORT, EM_SETLIMITTEXT, 5, 0);
            SendDlgItemMessageW(window, IDC_TRANSLATION_MODEL, EM_SETLIMITTEXT, 128, 0);
            for (const auto id : {IDC_TRANSLATION_EXE, IDC_TRANSLATION_GGUF})
                SendDlgItemMessageW(window, id, EM_SETLIMITTEXT, MaxPathLength, 0);
            SendDlgItemMessageW(window, IDC_TRANSLATION_ARGS, EM_SETLIMITTEXT, MaxArgsLength, 0);
            return TRUE;
        }
        if (msg != WM_COMMAND || !settings)
            return FALSE;
        switch (LOWORD(wp)) {
        case IDOK: {
            auto next = *settings;
            if (ReadDialog(window, next)) {
                *settings = std::move(next);
                EndDialog(window, IDOK);
            }
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(window, IDCANCEL);
            return TRUE;
        case IDC_TRANSLATION_EXE_BROWSE:
        case IDC_TRANSLATION_GGUF_BROWSE: {
            const bool model = LOWORD(wp) == IDC_TRANSLATION_GGUF_BROWSE;
            const int edit = model ? IDC_TRANSLATION_GGUF : IDC_TRANSLATION_EXE;
            const auto file = ChooseExistingFile(window, ReadWindowText(GetDlgItem(window, edit)),
                model ? L"GGUF モデル (*.gguf)\0*.gguf\0" : L"実行ファイル (*.exe)\0*.exe\0");
            if (!file.empty())
                SetDlgItemTextW(window, edit, file.c_str());
            return TRUE;
        }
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

std::wstring ChooseExistingFile(HWND owner, const std::wstring& initial, const wchar_t* filter)
{
    std::wstring filename(MaxPathLength + 1, L'\0');
    if (initial.size() < filename.size())
        std::copy(initial.begin(), initial.end(), filename.begin());
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = filter;
    dialog.lpstrFile = filename.data();
    dialog.nMaxFile = static_cast<DWORD>(filename.size());
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&dialog) ? std::wstring(filename.c_str()) : std::wstring{};
}

TranslationSettings LoadTranslationSettings(const std::wstring& path)
{
    TranslationSettings settings;
    auto readText = [&](const wchar_t* key, const std::wstring& fallback) {
        std::wstring value(MaxPathLength + 1, L'\0');
        const auto length = GetPrivateProfileStringW(Section, key, fallback.c_str(), value.data(),
            static_cast<DWORD>(value.size()), path.c_str());
        value.resize(length);
        return value;
    };
    auto number = [&](const wchar_t* key, int fallback = 0) {
        return GetPrivateProfileIntW(Section, key, fallback, path.c_str());
    };
    settings.Enabled = number(L"Enabled") != 0;
    settings.Both = number(L"ShowOriginal") != 0;
    settings.TranslateGemma = number(L"TranslateGemma") != 0;
    settings.Port = static_cast<int>(std::clamp(number(L"Port", settings.Port), 1u, 65535u));
    settings.Target = readText(L"TargetLanguage", settings.Target);
    settings.Model = readText(L"Model", settings.Model);
    settings.Server = readText(L"Server", {});
    settings.ServerModel = readText(L"ServerModel", {});
    settings.ServerArgs = readText(L"ServerArgs", settings.ServerArgs);
    return settings;
}

bool SaveTranslationSettings(const std::wstring& path, const TranslationSettings& settings)
{
    // Give the profile API a UTF-16 file so Japanese paths are preserved.
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        constexpr wchar_t bom = L'\ufeff';
        DWORD written = 0;
        const bool ok = WriteFile(file, &bom, sizeof(bom), &written, nullptr)
            && written == sizeof(bom);
        CloseHandle(file);
        if (!ok)
            return false;
    } else if (GetLastError() != ERROR_FILE_EXISTS) {
        return false;
    }

    std::wstring entries;
    auto append = [&](const wchar_t* key, std::wstring_view value) {
        entries += key;
        entries += L'=';
        entries += value;
        entries += L'\0';
    };
    append(L"Enabled", settings.Enabled ? L"1" : L"0");
    append(L"ShowOriginal", settings.Both ? L"1" : L"0");
    append(L"TranslateGemma", settings.TranslateGemma ? L"1" : L"0");
    append(L"Port", std::to_wstring(settings.Port));
    append(L"TargetLanguage", settings.Target);
    append(L"Model", settings.Model);
    append(L"Server", settings.Server);
    append(L"ServerModel", settings.ServerModel);
    append(L"ServerArgs", settings.ServerArgs);
    return WritePrivateProfileSectionW(Section, entries.c_str(), path.c_str()) != FALSE;
}

const wchar_t* TranslationSettingsError(const TranslationSettings& settings)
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
    if (!settings.Server.empty()) {
        if (!CleanValue(settings.Server) || settings.Server.find(L'"') != settings.Server.npos
                || !IsLocalFile(settings.Server))
            return L"自動起動する llama-server.exe の絶対パスを指定してください。";
        if (!CleanValue(settings.ServerModel) || settings.ServerModel.find(L'"') != settings.ServerModel.npos
                || !IsLocalFile(settings.ServerModel))
            return L"自動起動用の GGUF モデルの絶対パスを指定してください。";
    }
    if (!CleanValue(settings.ServerArgs) || settings.ServerArgs.size() > MaxArgsLength
            || !CleanValue(settings.ServerModel))
        return L"起動引数または GGUF モデルの指定を確認してください。";
    return nullptr;
}

bool EditTranslationSettings(HWND owner, HINSTANCE instance, TranslationSettings& settings)
{
    const INT_PTR result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_TRANSLATION),
        owner, TranslationProc, reinterpret_cast<LPARAM>(&settings));
    if (result == -1)
        MessageBoxW(owner, L"翻訳設定を開けませんでした。", L"WhisperCaption WASAPI", MB_ICONERROR);
    return result == IDOK;
}
