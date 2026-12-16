#pragma once

#include "Recognizer.h"
#include <filesystem>

enum class AppTheme { System, Light, Dark };

struct AppSettings {
    AppTheme Theme = AppTheme::System;
    std::wstring Model;
    std::string Language = "ja";
    bool Gpu = true;
    std::wstring Output;
    std::wstring Application;
    std::wstring ApplicationTitle;
    TranslationSettings Translation;
    bool operator==(const AppSettings&) const = default;
};

AppSettings LoadAppSettings(const std::filesystem::path& path, const std::wstring& defaultModel);
bool SaveAppSettings(const std::filesystem::path& path, const AppSettings& settings);
