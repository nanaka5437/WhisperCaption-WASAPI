#pragma once

#include "Recognizer.h"
#include <filesystem>

enum class AppTheme { System, Light, Dark };

struct AppSettings {
    AppTheme Theme = AppTheme::System;
    bool LogTopmost = false; // Keep the caption log above other windows
    std::wstring Model;
    std::string Language = "ja";
    bool Gpu = true;
    std::wstring Output;
    std::wstring Application;
    std::wstring ApplicationTitle;
    TranslationSettings Translation;
    TranslationSettings ResolvedTranslation(const std::filesystem::path& directory) const;
    bool operator==(const AppSettings&) const = default;
};

std::wstring ResolveAppPath(const std::filesystem::path& directory, const std::wstring& value);
AppSettings LoadAppSettings(const std::filesystem::path& path, const std::wstring& defaultModel);
bool SaveAppSettings(const std::filesystem::path& path, const AppSettings& settings);
