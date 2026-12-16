#include "AppSettings.h"
#include <windows.h>
#include <algorithm>
#include <string_view>

namespace {
std::wstring ReadText(const std::filesystem::path& path, const wchar_t* section,
    const wchar_t* key, const std::wstring& fallback = {})
{
    std::wstring value(32768, L'\0');
    value.resize(GetPrivateProfileStringW(section, key, fallback.c_str(), value.data(),
        static_cast<DWORD>(value.size()), path.c_str()));
    return value;
}

TranslationSettings ReadTranslation(const std::filesystem::path& path)
{
    TranslationSettings settings;
    auto number = [&](const wchar_t* key, int fallback = 0) {
        return GetPrivateProfileIntW(L"Translation", key, fallback, path.c_str());
    };
    auto text = [&](const wchar_t* key, const std::wstring& fallback = {}) {
        return ReadText(path, L"Translation", key, fallback);
    };
    settings.Enabled = number(L"Enabled") != 0;
    settings.Both = number(L"ShowOriginal") != 0;
    settings.TranslateGemma = number(L"TranslateGemma") != 0;
    settings.Port = static_cast<int>(std::clamp(number(L"Port", settings.Port), 1u, 65535u));
    settings.Target = text(L"TargetLanguage", settings.Target);
    settings.Model = text(L"Model", settings.Model);
    settings.Server = text(L"Server");
    settings.ServerModel = text(L"ServerModel");
    settings.ServerArgs = text(L"ServerArgs", settings.ServerArgs);
    return settings;
}
}

std::wstring ResolveAppPath(const std::filesystem::path& directory, const std::wstring& value)
{
    const std::filesystem::path path(value);
    if (value.empty() || path.is_absolute())
        return value;
    // Drive-relative paths like C:foo depend on the caller's working directory.
    if (path.has_root_name() || path.has_root_directory())
        return {};
    return (directory / path).lexically_normal().wstring();
}

TranslationSettings AppSettings::ResolvedTranslation(const std::filesystem::path& directory) const
{
    auto result = Translation;
    // Only an explicitly blank server means "connect to an existing server".
    // Keep invalid paths nonempty so validation reports them.
    const auto server = ResolveAppPath(directory, result.Server);
    if (!server.empty())
        result.Server = server;
    result.ServerModel = ResolveAppPath(directory, result.ServerModel);
    return result;
}

AppSettings LoadAppSettings(const std::filesystem::path& path, const std::wstring& defaultModel)
{
    AppSettings settings;
    settings.Model = defaultModel;
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        settings.Translation = ReadTranslation(path.parent_path() / L"translation.ini");
        return settings;
    }
    const auto theme = ReadText(path, L"Appearance", L"Theme");
    settings.Theme = theme == L"dark" ? AppTheme::Dark :
        theme == L"light" ? AppTheme::Light : AppTheme::System;
    settings.LogTopmost = GetPrivateProfileIntW(L"Appearance", L"LogTopmost", 0, path.c_str()) != 0;
    settings.Model = ReadText(path, L"Recognition", L"Model", defaultModel);
    const auto language = ReadText(path, L"Recognition", L"Language", L"ja");
    settings.Language = language == L"en" ? "en" : language == L"auto" ? "auto" : "ja";
    settings.Gpu = GetPrivateProfileIntW(L"Recognition", L"Gpu", 1, path.c_str()) != 0;
    settings.Output = ReadText(path, L"Audio", L"OutputDevice");
    settings.Application = ReadText(path, L"Audio", L"Application");
    settings.ApplicationTitle = ReadText(path, L"Audio", L"ApplicationTitle");
    settings.Translation = ReadTranslation(path);
    return settings;
}

bool SaveAppSettings(const std::filesystem::path& path, const AppSettings& settings)
{
    std::wstring contents = L"\ufeff[Recognition]\r\n";
    auto append = [&](const wchar_t* key, std::wstring_view value) {
        contents += key;
        contents += L"=\"";
        for (const wchar_t character : value)
            contents += character == L'\r' || character == L'\n' ? L' ' : character;
        contents += L"\"\r\n";
    };
    append(L"Model", settings.Model);
    append(L"Language", settings.Language == "en" ? L"en" : settings.Language == "auto" ? L"auto" : L"ja");
    append(L"Gpu", settings.Gpu ? L"1" : L"0");
    contents += L"\r\n[Audio]\r\n";
    append(L"OutputDevice", settings.Output);
    append(L"Application", settings.Application);
    append(L"ApplicationTitle", settings.ApplicationTitle);
    contents += L"\r\n[Translation]\r\n";
    const auto& translation = settings.Translation;
    append(L"Enabled", translation.Enabled ? L"1" : L"0");
    append(L"ShowOriginal", translation.Both ? L"1" : L"0");
    append(L"TranslateGemma", translation.TranslateGemma ? L"1" : L"0");
    append(L"Port", std::to_wstring(translation.Port));
    append(L"TargetLanguage", translation.Target);
    append(L"Model", translation.Model);
    append(L"Server", translation.Server);
    append(L"ServerModel", translation.ServerModel);
    append(L"ServerArgs", translation.ServerArgs);

    contents += L"\r\n[Appearance]\r\n";
    append(L"Theme", settings.Theme == AppTheme::Dark ? L"dark" :
        settings.Theme == AppTheme::Light ? L"light" : L"system");
    append(L"LogTopmost", settings.LogTopmost ? L"1" : L"0");

    // Replace every section together, after writing the complete UTF-16 file.
    wchar_t temporary[MAX_PATH]{};
    if (!GetTempFileNameW(path.parent_path().c_str(), L"wca", 0, temporary))
        return false;
    const HANDLE file = CreateFileW(temporary, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    bool saved = false;
    if (file != INVALID_HANDLE_VALUE) {
        const DWORD bytes = static_cast<DWORD>(contents.size() * sizeof(wchar_t));
        DWORD written = 0;
        saved = WriteFile(file, contents.data(), bytes, &written, nullptr)
            && written == bytes && FlushFileBuffers(file);
        CloseHandle(file);
    }
    if (saved && MoveFileExW(temporary, path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    DeleteFileW(temporary);
    return false;
}
