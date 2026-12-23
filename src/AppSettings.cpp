#include "AppSettings.h"
#include <windows.h>
#include <algorithm>
#include <string_view>

namespace {
// The names of TranslationFormat in the ini, in its order.
constexpr const wchar_t* FormatNames[] = {L"generic", L"translategemma", L"plamo"};

std::wstring TrimWhitespace(std::wstring value)
{
    const auto start = value.find_first_not_of(L" \t");
    return start == value.npos ? std::wstring{}
        : value.substr(start, value.find_last_not_of(L" \t") - start + 1);
}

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
    const TranslationSettings defaults;
    auto number = [&](const wchar_t* key, int fallback = 0) {
        return GetPrivateProfileIntW(L"Translation", key, fallback, path.c_str());
    };
    auto text = [&](const wchar_t* key, const std::wstring& fallback = {}) {
        return ReadText(path, L"Translation", key, fallback);
    };
    auto trim = TrimWhitespace;
    settings.Enabled = number(L"Enabled") != 0;
    settings.Both = number(L"ShowOriginal") != 0;
    // TranslateGemma=1 of earlier versions, unless TranslationFormat is there.
    settings.Format = number(L"TranslateGemma") ? TranslationFormat::TranslateGemma : TranslationFormat::Generic;
    const auto format = trim(text(L"TranslationFormat"));
    for (size_t i = 0; i < std::size(FormatNames); ++i)
        if (!_wcsicmp(format.c_str(), FormatNames[i]))
            settings.Format = static_cast<TranslationFormat>(i);

    const auto portText = trim(text(L"Port"));
    if (!portText.empty() && portText.size() <= 5
            && portText.find_first_not_of(L"0123456789") == portText.npos) {
        const int parsed = std::stoi(portText);
        if (parsed >= 1 && parsed <= 65535)
            settings.Port = parsed;
    }

    constexpr std::wstring_view languageChars = L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_";
    const auto target = trim(text(L"TargetLanguage", defaults.Target));
    settings.Target = !target.empty() && target.size() <= 32
            && target.find_first_not_of(languageChars) == target.npos
        ? target : defaults.Target;

    const auto model = trim(text(L"Model", defaults.Model));
    settings.Model = !model.empty() && model.size() <= 128
            && model.find_first_of(L"\"\r\n") == model.npos
        ? model : defaults.Model;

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
    const auto theme = TrimWhitespace(ReadText(path, L"Appearance", L"Theme"));
    settings.Theme = !_wcsicmp(theme.c_str(), L"dark") ? AppTheme::Dark :
        !_wcsicmp(theme.c_str(), L"light") ? AppTheme::Light : AppTheme::System;
    settings.LogTopmost = GetPrivateProfileIntW(L"Appearance", L"LogTopmost", 0, path.c_str()) != 0;
    settings.Model = ReadText(path, L"Recognition", L"Model", defaultModel);
    settings.VadModel = ReadText(path, L"Recognition", L"VadModel", DefaultVadModel);
    if (settings.VadModel.empty())
        settings.VadModel = DefaultVadModel;
    const auto language = TrimWhitespace(ReadText(path, L"Recognition", L"Language", L"ja"));
    settings.Language = !_wcsicmp(language.c_str(), L"en") ? "en" :
        !_wcsicmp(language.c_str(), L"auto") ? "auto" : "ja";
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
    // Only a VAD model other than setup.ps1's: none of the dialogs shows it.
    if (settings.VadModel != DefaultVadModel)
        append(L"VadModel", settings.VadModel);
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
    // Replaces TranslateGemma, which the rewritten section no longer has.
    append(L"TranslationFormat", FormatNames[static_cast<size_t>(translation.Format)]);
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
    const auto parent = path.has_parent_path() ? path.parent_path() : std::filesystem::path(L".");
    const auto base = path.filename().wstring();
    const DWORD pid = GetCurrentProcessId();
    const ULONGLONG tick = GetTickCount64();
    HANDLE file = INVALID_HANDLE_VALUE;
    std::filesystem::path temporary;
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        temporary = parent / (base + L".tmp." + std::to_wstring(pid) + L"."
            + std::to_wstring(tick) + L"." + std::to_wstring(attempt));
        file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE)
            break;
        if (GetLastError() != ERROR_FILE_EXISTS)
            return false;
    }
    if (file == INVALID_HANDLE_VALUE)
        return false;

    bool saved = true;
    const auto* raw = reinterpret_cast<const char*>(contents.data());
    size_t remaining = contents.size() * sizeof(wchar_t);
    size_t offset = 0;
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>((std::min)(remaining, static_cast<size_t>(1024 * 1024)));
        DWORD written = 0;
        if (!WriteFile(file, raw + offset, chunk, &written, nullptr) || written == 0) {
            saved = false;
            break;
        }
        offset += written;
        remaining -= written;
    }
    if (saved)
        saved = FlushFileBuffers(file) != FALSE;
    CloseHandle(file);

    if (saved && MoveFileExW(temporary.c_str(), path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        // Flush Windows' per-process INI cache so subsequent reads see the new file.
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, path.c_str());
        return true;
    }
    DeleteFileW(temporary.c_str());
    return false;
}
