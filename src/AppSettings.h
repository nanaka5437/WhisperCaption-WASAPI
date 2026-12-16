#pragma once

#include "Recognizer.h"
#include <filesystem>

enum class AppTheme { System, Light, Dark };

// The Silero VAD model that setup.ps1 -Parakeet downloads.
inline constexpr wchar_t DefaultVadModel[] = L"silero-vad-309K-v6.2-F32.gguf";

struct AppSettings {
    AppTheme Theme = AppTheme::System;
    bool LogTopmost = false; // Keep the caption log above other windows
    std::wstring Model;  // *.bin: whisper.cpp; *.gguf: Parakeet (speech.cpp)
    std::wstring VadModel = DefaultVadModel; // Silero VAD, for a Parakeet model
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
